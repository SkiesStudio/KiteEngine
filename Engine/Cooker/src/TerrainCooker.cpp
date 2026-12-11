#include <Kite/TerrainCooker.hpp>

#include <Kite/Compression.hpp>
#include <Kite/DerivedCacheStore.hpp>
#include <Kite/Navigation/NavTypes.hpp>
#include <Kite/PhysicsMaterial.hpp>
#include <Kite/PhysicsShapeSerializer.hpp>
#include <Kite/SectionedBinaryContainer.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <locale>
#include <sstream>

namespace Kite {

    namespace {

        bool NibbleFromHex(char c, uint8_t& out) noexcept {
            if (c >= '0' && c <= '9') { out = static_cast<uint8_t>(c - '0'); return true; }
            if (c >= 'a' && c <= 'f') { out = static_cast<uint8_t>(10 + c - 'a'); return true; }
            if (c >= 'A' && c <= 'F') { out = static_cast<uint8_t>(10 + c - 'A'); return true; }
            return false;
        }

        // Byte-locked mirror of Plugins/Terrain/Runtime/src/TerrainContainer.cpp structures
        struct ChunkDirectoryEntryPOD {
            uint32_t HeightOffset = 0u;
            uint32_t HeightStoredSize = 0u;
            uint32_t HeightUncompressedSize = 0u;
            uint8_t HeightCompressed = 0u;
            uint8_t HasHoles = 0u;
            uint8_t Reserved[2]{};
            uint32_t HoleOffset = 0u;
            uint32_t HoleByteSize = 0u;
            uint32_t Splat0Offset = 0u;
            uint32_t Splat0StoredSize = 0u;
            uint32_t Splat0UncompressedSize = 0u;
            uint32_t Splat1Offset = 0u;
            uint32_t Splat1StoredSize = 0u;
            uint32_t Splat1UncompressedSize = 0u;
            uint8_t Splat0Compressed = 0u;
            uint8_t Splat1Compressed = 0u;
            uint8_t Pad2[2]{};
            float ChunkMinY = 0.0f;
            float ChunkMaxY = 0.0f;
        };
        static_assert(std::is_trivially_copyable_v<ChunkDirectoryEntryPOD>);

        struct TerrMetaHeaderPOD {
            uint32_t Magic = 0x54455231u; // '1RET'
            uint32_t Width = 0u;
            uint32_t Depth = 0u;
            uint32_t ChunkSize = 33u;
            uint32_t ChunksX = 0u;
            uint32_t ChunksZ = 0u;
            uint32_t LayerCount = 1u;
            uint32_t SplatResolutionPerChunk = 32u;
            float Spacing = 1.0f;
            float Elevation = 0.0f;
            float MinHeight = 0.0f;
            float MaxHeight = 60.0f;
            float Friction = 0.85f;
            float Restitution = 0.05f;
            uint32_t SurfaceTagLen = 0u;
            uint32_t MaterialPathLen = 0u;
        };
        static_assert(std::is_trivially_copyable_v<TerrMetaHeaderPOD>);

        struct TerrHpgsHeaderPOD {
            uint32_t Magic = 0x53475048u; // 'HPGS'
            uint32_t FormatVersion = 3u;
            uint32_t PixelFormat = 1u;
            uint32_t TileSize = 128u;
            uint32_t TilesX = 0u;
            uint32_t TilesZ = 0u;
            uint32_t PageCount = 0u;
            uint32_t Width = 0u;
            uint32_t Depth = 0u;
            float MinHeight = 0.0f;
            float MaxHeight = 60.0f;
        };
        static_assert(std::is_trivially_copyable_v<TerrHpgsHeaderPOD>);

        struct TerrHpgsPageEntryPOD {
            uint32_t DataOffset = 0u;
            uint32_t StoredSize = 0u;
            uint32_t UncompressedSize = 0u;
            uint16_t PixelWidth = 0u;
            uint16_t PixelHeight = 0u;
            uint8_t Compressed = 0u;
            uint8_t Pad[3]{};
            float MinY = 0.0f;
            float MaxY = 0.0f;
        };
        static_assert(std::is_trivially_copyable_v<TerrHpgsPageEntryPOD>);

        struct TerrClipHeaderPOD {
            uint32_t Magic = 0x50494C43u; // 'CLIP'
            uint32_t FormatVersion = 3u;
            uint8_t RenderMode = 0u;
            uint8_t ClipmapEnabled = 0u;
            uint8_t HeightFormat = 0u;
            uint8_t Reserved = 0u;
            uint32_t AtlasTileSize = 256u;
            uint32_t AtlasTilesPerSide = 8u;
            uint32_t ClipmapRings = 8u;
            uint32_t DeformResolution = 1024u;
            uint32_t MaxPhysicsPatchesPerStep = 4u;
            float BaseCellMeters = 1.0f;
            float ClipmapRadiusMeters = 16384.0f;
            float DeformGridMeters = 256.0f;
            float CollisionDeformThreshold = 0.15f;
            float RTProxyRadiusMeters = 128.0f;
        };
        static_assert(std::is_trivially_copyable_v<TerrClipHeaderPOD>);

        bool ReadPod(const uint8_t*& cur, const uint8_t* end, void* dst, size_t size) noexcept {
            if (static_cast<size_t>(end - cur) < size) return false;
            std::memcpy(dst, cur, size);
            cur += size;
            return true;
        }

        bool ReadStr(const uint8_t*& cur, const uint8_t* end, std::string& out) {
            uint32_t len = 0u;
            if (!ReadPod(cur, end, &len, sizeof(len)) || len > (16u << 20)) return false;
            if (static_cast<size_t>(end - cur) < len) return false;
            out.assign(reinterpret_cast<const char*>(cur), len);
            cur += len;
            return true;
        }

        bool DecompressChunkSpan(const uint8_t* src,
                                 size_t storedSize,
                                 size_t expectedSize,
                                 bool compressed,
                                 std::vector<uint8_t>& outBuf) {
            if (!compressed) {
                if (storedSize != expectedSize) return false;
                outBuf.assign(src, src + storedSize);
                return true;
            }
            return DecompressLZ4(
                std::span<const uint8_t>(src, storedSize),
                static_cast<uint64_t>(expectedSize),
                outBuf,
                nullptr);
        }

        std::string SampleQuadDominantSurfaceTag(const ParsedTerrainKtdc& terrain, uint32_t qx, uint32_t qz) {
            if (terrain.Layers.empty()) {
                return terrain.SurfaceTag.empty() ? "Terrain" : terrain.SurfaceTag;
            }
            const std::string& fallback = terrain.SurfaceTag.empty() ? "Terrain" : terrain.SurfaceTag;
            const uint32_t clampedQx = std::min(qx, terrain.Width - 2u);
            const uint32_t clampedQz = std::min(qz, terrain.Depth - 2u);
            const uint32_t step = (terrain.ChunkSize > 1u) ? (terrain.ChunkSize - 1u) : 1u;
            const uint32_t cx = (terrain.ChunksX > 0u) ? std::min(clampedQx / step, terrain.ChunksX - 1u) : 0u;
            const uint32_t cz = (terrain.ChunksZ > 0u) ? std::min(clampedQz / step, terrain.ChunksZ - 1u) : 0u;
            const uint32_t chunkIdx = cz * terrain.ChunksX + cx;

            uint32_t bestLayer = 0u;
            if (chunkIdx < terrain.Chunks.size() && terrain.SplatResolutionPerChunk > 0u) {
                const auto& chunk = terrain.Chunks[chunkIdx];
                const uint32_t res = terrain.SplatResolutionPerChunk;
                const size_t expected = static_cast<size_t>(res) * res * 4u;
                const bool has0 = (chunk.Splat0RGBA.size() == expected);
                const bool has1 = (chunk.Splat1RGBA.size() == expected);
                if (has0 || has1) {
                    const uint32_t startX = cx * step;
                    const uint32_t startZ = cz * step;
                    const uint32_t endX = std::min(startX + step, terrain.Width - 1u);
                    const uint32_t endZ = std::min(startZ + step, terrain.Depth - 1u);
                    const float u = (static_cast<float>(clampedQx - startX) + 0.5f) /
                                    static_cast<float>(std::max(1u, endX - startX));
                    const float v = (static_cast<float>(clampedQz - startZ) + 0.5f) /
                                    static_cast<float>(std::max(1u, endZ - startZ));

                    const float fx = std::clamp(u, 0.0f, 1.0f) * static_cast<float>(res > 1u ? res - 1u : 0u);
                    const float fz = std::clamp(v, 0.0f, 1.0f) * static_cast<float>(res > 1u ? res - 1u : 0u);
                    const uint32_t x0 = std::min(static_cast<uint32_t>(std::floor(fx)), res > 1u ? res - 1u : 0u);
                    const uint32_t z0 = std::min(static_cast<uint32_t>(std::floor(fz)), res > 1u ? res - 1u : 0u);
                    const uint32_t x1 = std::min(x0 + 1u, res - 1u);
                    const uint32_t z1 = std::min(z0 + 1u, res - 1u);
                    const float tx = fx - static_cast<float>(x0);
                    const float tz = fz - static_cast<float>(z0);

                    std::array<float, 8> w{};
                    auto readBilinear = [&](const std::vector<uint8_t>& buf, int base) {
                        const size_t p00 = (static_cast<size_t>(z0) * res + x0) * 4u;
                        const size_t p10 = (static_cast<size_t>(z0) * res + x1) * 4u;
                        const size_t p01 = (static_cast<size_t>(z1) * res + x0) * 4u;
                        const size_t p11 = (static_cast<size_t>(z1) * res + x1) * 4u;
                        for (int c = 0; c < 4; ++c) {
                            const float c00 = static_cast<float>(buf[p00 + c]) / 255.0f;
                            const float c10 = static_cast<float>(buf[p10 + c]) / 255.0f;
                            const float c01 = static_cast<float>(buf[p01 + c]) / 255.0f;
                            const float c11 = static_cast<float>(buf[p11 + c]) / 255.0f;
                            const float hx0 = c00 + (c10 - c00) * tx;
                            const float hx1 = c01 + (c11 - c01) * tx;
                            w[base + c] = hx0 + (hx1 - hx0) * tz;
                        }
                    };
                    if (has0) readBilinear(chunk.Splat0RGBA, 0);
                    if (has1) readBilinear(chunk.Splat1RGBA, 4);

                    const uint32_t activeLayers = static_cast<uint32_t>(std::min<size_t>(terrain.Layers.size(), 8u));
                    float bestW = -1.0f;
                    for (uint32_t l = 0u; l < activeLayers; ++l) {
                        if (w[l] > bestW) {
                            bestW = w[l];
                            bestLayer = l;
                        }
                    }
                }
            }
            const auto& layer = terrain.Layers[bestLayer];
            return layer.SurfaceTag.empty() ? fallback : layer.SurfaceTag;
        }

    } // namespace

    bool TerrainCooker::HexDecode(std::string_view hex, std::string& out) {
        out.clear();
        if ((hex.size() % 2u) != 0u) return false;
        out.reserve(hex.size() / 2u);
        for (size_t i = 0; i < hex.size(); i += 2u) {
            uint8_t hi = 0u, lo = 0u;
            if (!NibbleFromHex(hex[i], hi) || !NibbleFromHex(hex[i + 1u], lo)) return false;
            out.push_back(static_cast<char>((hi << 4u) | lo));
        }
        return true;
    }

    bool TerrainCooker::DecodeHexToken(std::string_view token, std::string& out) {
        out.clear();
        if (token == "-") return true;
        if (token.size() < 2u || token[0] != 'h' || token[1] != ':') return false;
        return HexDecode(token.substr(2u), out);
    }

    bool TerrainCooker::ParsePassiveTerrainV2Payload(std::string_view payloadText, ParsedPassiveTerrainV2& out) {
        out = {};
        std::istringstream in{std::string(payloadText)};
        in.imbue(std::locale::classic());
        std::string tag;
        if (!(in >> tag)) return false;

        if (tag == "terrain-native-v1") {
            out.IsLegacyV1 = true;
            return true;
        }
        if (tag != "terrain-native-v2") {
            return false;
        }

        std::string tagTok, assetTok, dataTok, matTok;
        size_t layerCount = 0u;
        if (!(in >> out.Width >> out.Depth >> out.ChunkSize >> out.SplatResolutionPerChunk >>
              out.Spacing >> out.Elevation >> out.MinHeight >> out.MaxHeight >>
              out.Friction >> out.Restitution >> tagTok >> assetTok >> dataTok >> matTok >> layerCount)) {
            return false;
        }
        if (out.Width < 2u || out.Depth < 2u || out.Width > 8192u || out.Depth > 8192u ||
            (out.ChunkSize != 33u && out.ChunkSize != 65u) ||
            layerCount < 1u || layerCount > 8u) {
            return false;
        }
        if (!DecodeHexToken(tagTok, out.SurfaceTag) ||
            !DecodeHexToken(assetTok, out.AssetPath) ||
            !DecodeHexToken(dataTok, out.DataPath) ||
            !DecodeHexToken(matTok, out.MaterialPath)) {
            return false;
        }
        if (out.SurfaceTag.empty()) out.SurfaceTag = "Terrain";

        out.Layers.resize(layerCount);
        for (size_t i = 0u; i < layerCount; ++i) {
            auto& l = out.Layers[i];
            std::string nTok, aTok, noTok, oTok, sTok;
            if (!(in >> nTok >> aTok >> noTok >> oTok >> sTok >>
                  l.TilingScale >> l.RoughnessScale >> l.MetallicScale >>
                  l.GroundAlbedoRGB[0] >> l.GroundAlbedoRGB[1] >> l.GroundAlbedoRGB[2] >>
                  l.SlopeMinDeg >> l.SlopeMaxDeg >> l.HeightMin >> l.HeightMax)) {
                return false;
            }
            if (!DecodeHexToken(nTok, l.Name) ||
                !DecodeHexToken(aTok, l.AlbedoPath) ||
                !DecodeHexToken(noTok, l.NormalPath) ||
                !DecodeHexToken(oTok, l.ORMPath) ||
                !DecodeHexToken(sTok, l.SurfaceTag)) {
                return false;
            }
            if (l.Name.empty()) l.Name = "Layer" + std::to_string(i);
            if (l.SurfaceTag.empty()) l.SurfaceTag = out.SurfaceTag;
        }

        in >> std::ws;
        while (!in.eof()) {
            std::string opt;
            if (!(in >> opt)) return false;
            if (opt.rfind("streaming=", 0) == 0) {
                int en = 0;
                try {
                    en = std::stoi(opt.substr(10));
                } catch (...) {
                    return false;
                }
                uint32_t conc = 4u;
                if (!(in >> out.StreamInRadius >> out.StreamOutRadius >>
                      out.StreamRamBudgetBytes >> out.StreamVramBudgetBytes >> conc)) {
                    return false;
                }
                out.EnableStreaming = (en != 0);
                out.StreamMaxConcurrentLoads = std::clamp(conc, 1u, 16u);
            } else if (opt.rfind("clipmap=", 0) == 0) {
                int modeVal = 0;
                try {
                    modeVal = std::stoi(opt.substr(8));
                } catch (...) {
                    return false;
                }
                if (!(in >> out.ClipmapHeightFormat
                         >> out.ClipmapAtlasTileSize
                         >> out.ClipmapAtlasTilesPerSide
                         >> out.ClipmapRings
                         >> out.ClipmapBaseCellMeters
                         >> out.ClipmapRadiusMeters
                         >> out.DeformResolution
                         >> out.DeformGridMeters
                         >> out.CollisionDeformThreshold
                         >> out.MaxPhysicsPatchesPerStep
                         >> out.RTProxyRadiusMeters)) {
                    return false;
                }
                out.HasClipmapConfig = true;
                out.ClipmapEnabled = (modeVal != 0);
            } else {
                return false;
            }
            in >> std::ws;
        }
        return true;
    }

    bool TerrainCooker::ParseKtdcTerrain(std::span<const uint8_t> bytes,
                                         ParsedTerrainKtdc& out,
                                         std::string* outError) {
        out = {};
        SectionedBinaryReader reader;
        if (!reader.Parse(bytes, "TERR", outError)) {
            return false;
        }
        if (!reader.ValidateMandatorySections(outError)) {
            return false;
        }

        std::span<const uint8_t> secMeta, secChkh, secHole, secSpla;
        if (reader.ReadSection("META", 1u, secMeta, outError) != SectionedBinaryReader::SectionReadStatus::Ok ||
            reader.ReadSection("CHKH", 1u, secChkh, outError) != SectionedBinaryReader::SectionReadStatus::Ok ||
            reader.ReadSection("HOLE", 1u, secHole, outError) != SectionedBinaryReader::SectionReadStatus::Ok ||
            reader.ReadSection("SPLA", 1u, secSpla, outError) != SectionedBinaryReader::SectionReadStatus::Ok) {
            if (outError && outError->empty()) {
                *outError = "KTDC TERR missing mandatory META/CHKH/HOLE/SPLA section";
            }
            return false;
        }

        SHA256Hasher layrHasher;
        layrHasher.Update(secChkh.data(), secChkh.size());
        std::span<const uint8_t> secLayr;
        if (reader.ReadSection("LAYR", 2u, secLayr, nullptr) == SectionedBinaryReader::SectionReadStatus::Ok) {
            out.HasLayrSection = true;
            layrHasher.Update(secLayr.data(), secLayr.size());
        }
        out.LayrAndHeightHash = layrHasher.Finalize();

        std::span<const uint8_t> secHlod;
        if (reader.ReadSection("HLOD", 1u, secHlod, nullptr) == SectionedBinaryReader::SectionReadStatus::Ok &&
            secHlod.size() >= 48u) {
            uint32_t hlodMagic = 0u, hlodVer = 0u;
            std::memcpy(&hlodMagic, secHlod.data(), sizeof(hlodMagic));
            std::memcpy(&hlodVer, secHlod.data() + 4u, sizeof(hlodVer));
            if (hlodMagic == 0x484C4F44u && hlodVer == 1u) {
                out.HasHlodSection = true;
                std::memcpy(out.EmbeddedHlodSourceHash.Bytes.data(), secHlod.data() + 8u, 32u);
            }
        }

        const uint8_t* cur = secMeta.data();
        const uint8_t* end = cur + secMeta.size();
        TerrMetaHeaderPOD meta{};
        if (!ReadPod(cur, end, &meta, sizeof(meta)) || meta.Magic != 0x54455231u) {
            if (outError) *outError = "Invalid KTDC TERR META header";
            return false;
        }

        out.Width = meta.Width;
        out.Depth = meta.Depth;
        out.ChunkSize = meta.ChunkSize;
        out.ChunksX = meta.ChunksX;
        out.ChunksZ = meta.ChunksZ;
        out.SplatResolutionPerChunk = meta.SplatResolutionPerChunk;
        out.Spacing = meta.Spacing;
        out.Elevation = meta.Elevation;
        out.MinHeight = meta.MinHeight;
        out.MaxHeight = meta.MaxHeight;
        out.Friction = meta.Friction;
        out.Restitution = meta.Restitution;

        if (!ReadStr(cur, end, out.SurfaceTag) || !ReadStr(cur, end, out.MaterialPath)) {
            if (outError) *outError = "Truncated KTDC TERR META strings";
            return false;
        }
        if (out.Width < 2u || out.Depth < 2u || (out.ChunkSize != 33u && out.ChunkSize != 65u) ||
            meta.LayerCount == 0u || meta.LayerCount > 8u ||
            out.SplatResolutionPerChunk == 0u || out.SplatResolutionPerChunk > 512u ||
            !std::isfinite(out.Spacing) || out.Spacing <= 0.0f ||
            !std::isfinite(out.MinHeight) || !std::isfinite(out.MaxHeight) || out.MaxHeight < out.MinHeight) {
            if (outError) *outError = "Invalid KTDC TERR dimensions or bounds";
            return false;
        }

        const uint32_t step = out.ChunkSize - 1u;
        const uint32_t expectedCx = ((out.Width - 1u) + step - 1u) / step;
        const uint32_t expectedCz = ((out.Depth - 1u) + step - 1u) / step;
        if (out.ChunksX != expectedCx || out.ChunksZ != expectedCz) {
            if (outError) *outError = "KTDC TERR chunk grid mismatch";
            return false;
        }

        const uint32_t totalChunks = out.ChunksX * out.ChunksZ;
        std::vector<ChunkDirectoryEntryPOD> chunkDir(totalChunks);
        if (!ReadPod(cur, end, chunkDir.data(), chunkDir.size() * sizeof(ChunkDirectoryEntryPOD))) {
            if (outError) *outError = "Truncated KTDC TERR chunk directory";
            return false;
        }

        out.Layers.resize(meta.LayerCount);
        for (uint32_t i = 0u; i < meta.LayerCount; ++i) {
            auto& l = out.Layers[i];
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
                if (outError) *outError = "Truncated KTDC TERR layer table";
                return false;
            }
        }

        out.Heights.assign(static_cast<size_t>(out.Width) * out.Depth, 0.0f);
        out.HoleQuads.assign(static_cast<size_t>(out.Width - 1u) * (out.Depth - 1u), 0u);
        out.Chunks.resize(totalChunks);

        const size_t expectedHeightBytes = static_cast<size_t>(out.ChunkSize) * out.ChunkSize * sizeof(uint16_t);
        const size_t expectedSplatBytes = static_cast<size_t>(out.SplatResolutionPerChunk) * out.SplatResolutionPerChunk * 4u;
        const float heightSpan = out.MaxHeight - out.MinHeight;
        std::vector<uint8_t> rawBuf;

        for (uint32_t cz = 0u; cz < out.ChunksZ; ++cz) {
            for (uint32_t cx = 0u; cx < out.ChunksX; ++cx) {
                const uint32_t chunkIdx = cz * out.ChunksX + cx;
                const auto& dir = chunkDir[chunkIdx];
                if (static_cast<uint64_t>(dir.HeightOffset) + dir.HeightStoredSize > secChkh.size() ||
                    static_cast<uint64_t>(dir.HoleOffset) + dir.HoleByteSize > secHole.size() ||
                    static_cast<uint64_t>(dir.Splat0Offset) + dir.Splat0StoredSize > secSpla.size() ||
                    static_cast<uint64_t>(dir.Splat1Offset) + dir.Splat1StoredSize > secSpla.size()) {
                    if (outError) *outError = "KTDC TERR chunk offset out of bounds";
                    return false;
                }

                if (!DecompressChunkSpan(secChkh.data() + dir.HeightOffset,
                                         dir.HeightStoredSize,
                                         dir.HeightUncompressedSize,
                                         dir.HeightCompressed != 0u,
                                         rawBuf) ||
                    rawBuf.size() != expectedHeightBytes) {
                    if (outError) *outError = "KTDC TERR CHKH decompression/size failure";
                    return false;
                }

                const auto* u16 = reinterpret_cast<const uint16_t*>(rawBuf.data());
                const uint32_t baseX = cx * step;
                const uint32_t baseZ = cz * step;
                for (uint32_t lz = 0u; lz < out.ChunkSize; ++lz) {
                    const uint32_t gz = baseZ + lz;
                    if (gz >= out.Depth) continue;
                    for (uint32_t lx = 0u; lx < out.ChunkSize; ++lx) {
                        const uint32_t gx = baseX + lx;
                        if (gx >= out.Width) continue;
                        const float norm = static_cast<float>(u16[static_cast<size_t>(lz) * out.ChunkSize + lx]) / 65535.0f;
                        out.Heights[static_cast<size_t>(gz) * out.Width + gx] = out.MinHeight + norm * heightSpan;
                    }
                }

                if (dir.HasHoles != 0u && dir.HoleByteSize > 0u) {
                    const uint32_t qSide = out.ChunkSize - 1u;
                    const uint8_t* hPtr = secHole.data() + dir.HoleOffset;
                    for (uint32_t lqz = 0u; lqz < qSide; ++lqz) {
                        const uint32_t gqz = baseZ + lqz;
                        if (gqz + 1u >= out.Depth) continue;
                        for (uint32_t lqx = 0u; lqx < qSide; ++lqx) {
                            const uint32_t gqx = baseX + lqx;
                            if (gqx + 1u >= out.Width) continue;
                            const uint32_t localBit = lqz * qSide + lqx;
                            if ((localBit >> 3u) < dir.HoleByteSize) {
                                out.HoleQuads[static_cast<size_t>(gqz) * (out.Width - 1u) + gqx] =
                                    (hPtr[localBit >> 3u] >> (localBit & 7u)) & 1u;
                            }
                        }
                    }
                }

                if (!DecompressChunkSpan(secSpla.data() + dir.Splat0Offset,
                                         dir.Splat0StoredSize,
                                         expectedSplatBytes,
                                         dir.Splat0Compressed != 0u,
                                         out.Chunks[chunkIdx].Splat0RGBA) ||
                    !DecompressChunkSpan(secSpla.data() + dir.Splat1Offset,
                                         dir.Splat1StoredSize,
                                         expectedSplatBytes,
                                         dir.Splat1Compressed != 0u,
                                         out.Chunks[chunkIdx].Splat1RGBA)) {
                    if (outError) *outError = "KTDC TERR SPLA decompression failure";
                    return false;
                }
            }
        }

        // TERR v3 Compact R16_UNORM Height-Pages validation ('HPGS')
        {
            std::span<const uint8_t> secHpgs;
            const auto hpgsStatus = reader.ReadSection("HPGS", 3u, secHpgs, nullptr);
            if (hpgsStatus == SectionedBinaryReader::SectionReadStatus::CorruptChecksum ||
                hpgsStatus == SectionedBinaryReader::SectionReadStatus::VersionMismatch ||
                hpgsStatus == SectionedBinaryReader::SectionReadStatus::OutOfBounds) {
                if (outError) *outError = "KTDC TERR v3 HPGS section invalid or corrupt";
                return false;
            }
            if (hpgsStatus == SectionedBinaryReader::SectionReadStatus::Ok) {
                const uint8_t* hCur = secHpgs.data();
                const uint8_t* hEnd = hCur + secHpgs.size();
                TerrHpgsHeaderPOD hHdr{};
                if (!ReadPod(hCur, hEnd, &hHdr, sizeof(hHdr)) ||
                    hHdr.Magic != 0x53475048u || hHdr.FormatVersion != 3u || hHdr.PixelFormat != 1u ||
                    hHdr.TileSize == 0u || hHdr.Width != out.Width || hHdr.Depth != out.Depth ||
                    hHdr.PageCount == 0u || hHdr.PageCount != hHdr.TilesX * hHdr.TilesZ) {
                    if (outError) *outError = "KTDC TERR v3 HPGS header mismatch";
                    return false;
                }
                std::vector<TerrHpgsPageEntryPOD> pageDir(hHdr.PageCount);
                if (!ReadPod(hCur, hEnd, pageDir.data(), pageDir.size() * sizeof(TerrHpgsPageEntryPOD))) {
                    if (outError) *outError = "KTDC TERR v3 HPGS page directory truncated";
                    return false;
                }
                const uint8_t* pageDataBase = hCur;
                const size_t pageDataSize = static_cast<size_t>(hEnd - hCur);
                std::vector<uint8_t> pageScratch;
                for (uint32_t pi = 0u; pi < hHdr.PageCount; ++pi) {
                    const auto& pe = pageDir[pi];
                    const size_t expectedPageBytes = static_cast<size_t>(pe.PixelWidth) * pe.PixelHeight * sizeof(uint16_t);
                    if (pe.PixelWidth == 0u || pe.PixelHeight == 0u || pe.UncompressedSize != expectedPageBytes ||
                        static_cast<uint64_t>(pe.DataOffset) + pe.StoredSize > pageDataSize ||
                        !DecompressChunkSpan(pageDataBase + pe.DataOffset, pe.StoredSize,
                                             expectedPageBytes, pe.Compressed != 0u, pageScratch)) {
                        if (outError) *outError = "KTDC TERR v3 HPGS page payload corrupt";
                        return false;
                    }
                }
                out.HasCompactHeightPages = true;
                out.IsTerrV3 = true;
                out.CompactHeightPageTileSize = hHdr.TileSize;
                out.CompactHeightPageCount = hHdr.PageCount;
                out.CompactHeightPagePayloadBytes = secHpgs.size();
            }
        }

        // TERR v3 Clipmap & Deform metadata ('CLIP')
        {
            std::span<const uint8_t> secClip;
            const auto clipStatus = reader.ReadSection("CLIP", 3u, secClip, nullptr);
            if (clipStatus == SectionedBinaryReader::SectionReadStatus::CorruptChecksum ||
                clipStatus == SectionedBinaryReader::SectionReadStatus::VersionMismatch ||
                clipStatus == SectionedBinaryReader::SectionReadStatus::OutOfBounds) {
                if (outError) *outError = "KTDC TERR v3 CLIP section invalid or corrupt";
                return false;
            }
            if (clipStatus == SectionedBinaryReader::SectionReadStatus::Ok) {
                const uint8_t* cCur = secClip.data();
                const uint8_t* cEnd = cCur + secClip.size();
                TerrClipHeaderPOD ch{};
                if (!ReadPod(cCur, cEnd, &ch, sizeof(ch)) || ch.Magic != 0x50494C43u || ch.FormatVersion != 3u) {
                    if (outError) *outError = "KTDC TERR v3 CLIP header corrupt";
                    return false;
                }
                out.HasClipmapSection = true;
                out.IsTerrV3 = true;
                out.ClipmapEnabled = (ch.ClipmapEnabled != 0u) || (ch.RenderMode == 1u);
                out.ClipmapBaseCellMeters = ch.BaseCellMeters;
                out.ClipmapRadiusMeters = ch.ClipmapRadiusMeters;
                out.DeformGridMeters = ch.DeformGridMeters;
                out.DeformResolution = ch.DeformResolution;
                out.CollisionDeformThreshold = ch.CollisionDeformThreshold;
                out.MaxPhysicsPatchesPerStep = ch.MaxPhysicsPatchesPerStep;
                out.RTProxyRadiusMeters = ch.RTProxyRadiusMeters;
            }
        }

        // M51 Linked Material & Relief metadata ('M51L', optional fallback)
        {
            std::span<const uint8_t> secM51;
            const auto m51Status = reader.ReadSection("M51L", 1u, secM51, nullptr);
            if (m51Status == SectionedBinaryReader::SectionReadStatus::CorruptChecksum ||
                m51Status == SectionedBinaryReader::SectionReadStatus::VersionMismatch ||
                m51Status == SectionedBinaryReader::SectionReadStatus::OutOfBounds) {
                if (outError) *outError = "KTDC TERR M51L section invalid or corrupt";
                return false;
            }
            if (m51Status == SectionedBinaryReader::SectionReadStatus::Ok && secM51.size() >= sizeof(uint32_t)) {
                const uint8_t* mCur = secM51.data();
                const uint8_t* mEnd = mCur + secM51.size();
                uint32_t lc = 0u;
                if (ReadPod(mCur, mEnd, &lc, sizeof(lc))) {
                    const uint32_t readN = (std::min)(lc, static_cast<uint32_t>(out.Layers.size()));
                    for (uint32_t i = 0u; i < readN; ++i) {
                        auto& l = out.Layers[i];
                        uint8_t syncByte = 1u;
                        if (!ReadStr(mCur, mEnd, l.MaterialPath) ||
                            !ReadStr(mCur, mEnd, l.HeightPath) ||
                            !ReadStr(mCur, mEnd, l.DetailNormalPath) ||
                            !ReadPod(mCur, mEnd, &syncByte, sizeof(syncByte)) ||
                            !ReadPod(mCur, mEnd, &l.NormalStrength, sizeof(l.NormalStrength)) ||
                            !ReadPod(mCur, mEnd, &l.HeightScale, sizeof(l.HeightScale)) ||
                            !ReadPod(mCur, mEnd, &l.DisplacementMagnitude, sizeof(l.DisplacementMagnitude)) ||
                            !ReadPod(mCur, mEnd, &l.DisplacementCenter, sizeof(l.DisplacementCenter)) ||
                            !ReadPod(mCur, mEnd, &l.ReliefMode, sizeof(l.ReliefMode))) {
                            if (outError) *outError = "Truncated KTDC TERR M51L layer record";
                            return false;
                        }
                        l.SyncFromMaterialAsset = (syncByte != 0u);
                    }
                }
            }
        }
        return true;
    }

    void TerrainCooker::BuildWalkableTriangles(const ParsedTerrainKtdc& terrain,
                                               std::vector<glm::vec3>& outVertices,
                                               std::vector<uint32_t>& outIndices,
                                               std::vector<uint32_t>* outPerTriSurfaceTagIds,
                                               bool useNavSurfaceTagHash) {
        outVertices.clear();
        outIndices.clear();
        if (outPerTriSurfaceTagIds) outPerTriSurfaceTagIds->clear();

        if (terrain.Width < 2u || terrain.Depth < 2u ||
            terrain.Heights.size() != static_cast<size_t>(terrain.Width) * terrain.Depth) {
            return;
        }

        outVertices.reserve(static_cast<size_t>(terrain.Width) * terrain.Depth);
        for (uint32_t z = 0u; z < terrain.Depth; ++z) {
            for (uint32_t x = 0u; x < terrain.Width; ++x) {
                const float h = terrain.Elevation + terrain.Heights[static_cast<size_t>(z) * terrain.Width + x];
                outVertices.emplace_back(
                    static_cast<float>(x) * terrain.Spacing,
                    h,
                    static_cast<float>(z) * terrain.Spacing);
            }
        }

        const uint32_t quadW = terrain.Width - 1u;
        const uint32_t quadD = terrain.Depth - 1u;
        outIndices.reserve(static_cast<size_t>(quadW) * quadD * 6u);
        if (outPerTriSurfaceTagIds) outPerTriSurfaceTagIds->reserve(static_cast<size_t>(quadW) * quadD * 2u);

        for (uint32_t qz = 0u; qz < quadD; ++qz) {
            for (uint32_t qx = 0u; qx < quadW; ++qx) {
                const size_t holeIdx = static_cast<size_t>(qz) * quadW + qx;
                if (holeIdx < terrain.HoleQuads.size() && terrain.HoleQuads[holeIdx] != 0u) {
                    continue;
                }
                const uint32_t i00 = qz * terrain.Width + qx;
                const uint32_t i10 = i00 + 1u;
                const uint32_t i01 = i00 + terrain.Width;
                const uint32_t i11 = i01 + 1u;

                // CCW +Y-up triangles
                outIndices.push_back(i00);
                outIndices.push_back(i01);
                outIndices.push_back(i10);
                outIndices.push_back(i10);
                outIndices.push_back(i01);
                outIndices.push_back(i11);

                if (outPerTriSurfaceTagIds) {
                    const std::string tag = SampleQuadDominantSurfaceTag(terrain, qx, qz);
                    const uint32_t tagId = useNavSurfaceTagHash
                        ? Navigation::ComputeNavSurfaceTagId(tag)
                        : SurfaceTagRegistry::ComputeTagId(tag);
                    outPerTriSurfaceTagIds->push_back(tagId);
                    outPerTriSurfaceTagIds->push_back(tagId);
                }
            }
        }
    }

    SHA256Digest TerrainCooker::ComputeTerrainPhysicsProductKey(uint64_t canonicalAssetUUID,
                                                                const std::string& normalizedDataPath,
                                                                const SHA256Digest& ktdcSourceHash,
                                                                const SHA256Digest& cookProfileHash) {
        SHA256Hasher depsHasher;
        depsHasher.Update("KITE_TERRAIN_PHYS_V2_PERQUAD_TAGS");
        depsHasher.UpdateU32(PhysicsShapeSerializer::GetExpectedJoltVersion());
        depsHasher.UpdateU32(PhysicsShapeSerializer::GetExpectedJoltFeatures());
        depsHasher.UpdateU32(kPhysicsCookedMetaSchemaVersion);

        DerivedProductKeyInput input;
        input.CanonicalAssetUUID = canonicalAssetUUID;
        input.NormalizedPath = normalizedDataPath;
        input.SourceContentHash = ktdcSourceHash;
        input.TransitiveDepsHash = depsHasher.Finalize();
        input.CookProfileHash = cookProfileHash;
        input.ProducerTag = "TerrainHeightField_PHYS_V2";
        input.ProducerSchemaVersion = ProducerSchemaVersion;
        input.ProducerToolVersion = PhysicsShapeSerializer::GetExpectedJoltVersion();
        return DerivedCacheStore::ComputeProductKey(input);
    }

    bool TerrainCooker::CookTerrainPhysicsBinary(const ParsedTerrainKtdc& terrain,
                                                 const SHA256Digest& productKey,
                                                 TerrainPhysicsCookResult& outResult) {
        outResult = {};
        outResult.ProductKey = productKey;
        outResult.DerivedPath = "derived/phys/terrain_" + productKey.ToHex().substr(0, 16) + ".kitephys";

        const std::string fallbackTag = terrain.SurfaceTag.empty() ? "Terrain" : terrain.SurfaceTag;
        (void)SurfaceTagRegistry::Get().Register(fallbackTag);
        for (const auto& layer : terrain.Layers) {
            if (!layer.SurfaceTag.empty()) {
                (void)SurfaceTagRegistry::Get().Register(layer.SurfaceTag);
            }
        }

        PhysicsShapeCookRequest req;
        req.Kind = PhysicsShapeKind::Mesh;
        req.Scale = glm::vec3(1.0f);
        req.CookMaterialIntoShape = true;
        req.Material.SurfaceTag = fallbackTag;
        req.Material.Friction = terrain.Friction;
        req.Material.Restitution = terrain.Restitution;

        KiteMeshSource meshSrc;
        meshSrc.Name = "TerrainHeightfield";
        BuildWalkableTriangles(terrain, meshSrc.Vertices, meshSrc.Indices, &req.PerTriangleSurfaceTagIds, false);
        if (meshSrc.Vertices.empty() || meshSrc.Indices.size() < 3u) {
            outResult.ErrorMessage = "Terrain has no walkable triangles to cook";
            return false;
        }

        PhysicsShapeCookResult shapeRes = PhysicsShapeCooker::CookShapeBinary(meshSrc, productKey, req);
        if (!shapeRes.Success) {
            outResult.ErrorMessage = shapeRes.ErrorMessage;
            return false;
        }

        outResult.Success = true;
        outResult.CookedBytes = std::move(shapeRes.CookedBytes);
        outResult.JoltVersion = shapeRes.JoltVersion;
        outResult.JoltFeatures = shapeRes.JoltFeatures;
        outResult.TriangleCount = shapeRes.TriangleOrVertexCount;
        outResult.MaterialSlotCount = shapeRes.MaterialSlotCount;
        return true;
    }

    bool TerrainCooker::InspectKtdcContainerValidity(std::span<const uint8_t> bytes,
                                                     bool& outHeaderValid,
                                                     std::string* outError) {
        outHeaderValid = false;
        SectionedBinaryReader reader;
        if (!reader.Parse(bytes, "TERR", outError) || !reader.ValidateMandatorySections(outError)) {
            return false;
        }
        std::span<const uint8_t> secMeta, secChkh, secHole, secSpla;
        if (reader.ReadSection("META", 1u, secMeta, outError) != SectionedBinaryReader::SectionReadStatus::Ok ||
            reader.ReadSection("CHKH", 1u, secChkh, outError) != SectionedBinaryReader::SectionReadStatus::Ok ||
            reader.ReadSection("HOLE", 1u, secHole, outError) != SectionedBinaryReader::SectionReadStatus::Ok ||
            reader.ReadSection("SPLA", 1u, secSpla, outError) != SectionedBinaryReader::SectionReadStatus::Ok) {
            return false;
        }
        outHeaderValid = true;
        return true;
    }

    SHA256Digest TerrainCooker::ComputeTerrainHlodProductKey(uint64_t canonicalAssetUUID,
                                                            const std::string& normalizedDataPath,
                                                            const SHA256Digest& layrAndHeightHash,
                                                            const SHA256Digest& cookProfileHash) {
        SHA256Hasher depsHasher;
        depsHasher.Update("KITE_TERRAIN_HLOD_V2_SHADED");
        depsHasher.UpdateU32(4u);  // 4x4 superchunk span
        depsHasher.UpdateU32(17u); // 17x17 grid side

        DerivedProductKeyInput input;
        input.CanonicalAssetUUID = canonicalAssetUUID;
        input.NormalizedPath = normalizedDataPath;
        input.SourceContentHash = layrAndHeightHash;
        input.TransitiveDepsHash = depsHasher.Finalize();
        input.CookProfileHash = cookProfileHash;
        input.ProducerTag = "TerrainDistantHLOD_V2";
        input.ProducerSchemaVersion = ProducerSchemaVersion;
        input.ProducerToolVersion = 2u;
        return DerivedCacheStore::ComputeProductKey(input);
    }

    bool TerrainCooker::CookTerrainHlodBinary(const ParsedTerrainKtdc& terrain,
                                              const SHA256Digest& productKey,
                                              TerrainHlodCookResult& outResult) {
        outResult = {};
        outResult.ProductKey = productKey;
        outResult.SourceLayrHash = terrain.LayrAndHeightHash;
        outResult.DerivedPath = "derived/hlod/terrain_" + productKey.ToHex().substr(0, 16) + ".kitehlod";

        if (terrain.Width < 2u || terrain.Depth < 2u || terrain.ChunksX == 0u || terrain.ChunksZ == 0u ||
            terrain.Heights.size() != static_cast<size_t>(terrain.Width) * terrain.Depth) {
            outResult.ErrorMessage = "Invalid terrain dimensions for HLOD cook";
            return false;
        }

        const uint32_t sxCount = (terrain.ChunksX + 3u) / 4u;
        const uint32_t szCount = (terrain.ChunksZ + 3u) / 4u;
        const uint32_t step = (terrain.ChunkSize > 1u) ? (terrain.ChunkSize - 1u) : 1u;
        constexpr uint32_t N = 17u;
        constexpr uint32_t Q = 16u;

        auto sampleH = [&](float gxF, float gzF) noexcept -> float {
            const float cx = std::clamp(gxF, 0.0f, static_cast<float>(terrain.Width - 1u));
            const float cz = std::clamp(gzF, 0.0f, static_cast<float>(terrain.Depth - 1u));
            const uint32_t x0 = static_cast<uint32_t>(std::floor(cx));
            const uint32_t z0 = static_cast<uint32_t>(std::floor(cz));
            const uint32_t x1 = std::min(x0 + 1u, terrain.Width - 1u);
            const uint32_t z1 = std::min(z0 + 1u, terrain.Depth - 1u);
            const float tx = cx - static_cast<float>(x0);
            const float tz = cz - static_cast<float>(z0);
            const float h00 = terrain.Heights[static_cast<size_t>(z0) * terrain.Width + x0];
            const float h10 = terrain.Heights[static_cast<size_t>(z0) * terrain.Width + x1];
            const float h01 = terrain.Heights[static_cast<size_t>(z1) * terrain.Width + x0];
            const float h11 = terrain.Heights[static_cast<size_t>(z1) * terrain.Width + x1];
            return (h00 + (h10 - h00) * tx) + ((h01 + (h11 - h01) * tx) - (h00 + (h10 - h00) * tx)) * tz;
        };

        std::vector<uint8_t> hlodPayload;
        auto pushVal = [&](const void* p, size_t sz) {
            const auto* b = static_cast<const uint8_t*>(p);
            hlodPayload.insert(hlodPayload.end(), b, b + sz);
        };
        const uint32_t magic = 0x484C4F44u;
        const uint32_t ver = 1u;
        pushVal(&magic, sizeof(magic));
        pushVal(&ver, sizeof(ver));
        pushVal(terrain.LayrAndHeightHash.Bytes.data(), 32u);
        pushVal(&sxCount, sizeof(sxCount));
        pushVal(&szCount, sizeof(szCount));

        struct SimpleVert {
            float Pos[3];
            float Nrm[3];
            float Tan[4];
            float UV[2];
            float Col[4];
        };
        static_assert(sizeof(SimpleVert) == 64u);

        for (uint32_t sz = 0u; sz < szCount; ++sz) {
            for (uint32_t sx = 0u; sx < sxCount; ++sx) {
                const uint32_t startX = sx * 4u * step;
                const uint32_t startZ = sz * 4u * step;
                const uint32_t endX = std::min((sx + 1u) * 4u * step, terrain.Width - 1u);
                const uint32_t endZ = std::min((sz + 1u) * 4u * step, terrain.Depth - 1u);

                float bmin[3]{ static_cast<float>(startX) * terrain.Spacing, 1e20f, static_cast<float>(startZ) * terrain.Spacing };
                float bmax[3]{ static_cast<float>(endX) * terrain.Spacing, -1e20f, static_cast<float>(endZ) * terrain.Spacing };
                std::vector<SimpleVert> verts;
                std::vector<uint32_t> inds;
                if (endX > startX && endZ > startZ) {
                    const float worldSpan = static_cast<float>(std::max(endX - startX, endZ - startZ)) * terrain.Spacing;
                    const float skirtDrop = std::max(terrain.Spacing * 4.0f, worldSpan * 0.08f);
                    const float span2 = std::max(1e-4f, 2.0f * terrain.Spacing);
                    verts.reserve(static_cast<size_t>(N) * N + static_cast<size_t>(N) * 8u);
                    for (uint32_t iz = 0u; iz < N; ++iz) {
                        const float v = static_cast<float>(iz) / static_cast<float>(Q);
                        const float gzF = static_cast<float>(startZ) + v * static_cast<float>(endZ - startZ);
                        for (uint32_t ix = 0u; ix < N; ++ix) {
                            const float u = static_cast<float>(ix) / static_cast<float>(Q);
                            const float gxF = static_cast<float>(startX) + u * static_cast<float>(endX - startX);
                            const float y = terrain.Elevation + sampleH(gxF, gzF);
                            const float hL = sampleH(gxF - 1.0f, gzF);
                            const float hR = sampleH(gxF + 1.0f, gzF);
                            const float hD = sampleH(gxF, gzF - 1.0f);
                            const float hU = sampleH(gxF, gzF + 1.0f);
                            float nx = -(hR - hL) / span2;
                            float ny = 1.0f;
                            float nz = -(hU - hD) / span2;
                            const float nLen = std::sqrt(nx * nx + ny * ny + nz * nz);
                            if (nLen > 1e-6f) {
                                nx /= nLen; ny /= nLen; nz /= nLen;
                            } else {
                                nx = 0.0f; ny = 1.0f; nz = 0.0f;
                            }
                            float tx = 1.0f;
                            float ty = (hR - hL) / span2;
                            const float tLen = std::sqrt(tx * tx + ty * ty);
                            if (tLen > 1e-6f) { tx /= tLen; ty /= tLen; }

                            std::array<float, 3> albedo{0.38f, 0.48f, 0.30f};
                            if (!terrain.Layers.empty()) {
                                albedo = terrain.Layers[0].GroundAlbedoRGB;
                                if (!terrain.Chunks.empty() && terrain.SplatResolutionPerChunk > 0u) {
                                    const uint32_t cx = std::min<uint32_t>(static_cast<uint32_t>(std::max(0.0f, gxF)) / step, terrain.ChunksX - 1u);
                                    const uint32_t cz = std::min<uint32_t>(static_cast<uint32_t>(std::max(0.0f, gzF)) / step, terrain.ChunksZ - 1u);
                                    const uint32_t ci = cz * terrain.ChunksX + cx;
                                    if (ci < terrain.Chunks.size()) {
                                        const auto& ch = terrain.Chunks[ci];
                                        const uint32_t res = terrain.SplatResolutionPerChunk;
                                        const size_t expected = static_cast<size_t>(res) * res * 4u;
                                        const float lu = std::clamp((gxF - static_cast<float>(cx * step)) / static_cast<float>(step), 0.0f, 1.0f);
                                        const float lv = std::clamp((gzF - static_cast<float>(cz * step)) / static_cast<float>(step), 0.0f, 1.0f);
                                        const uint32_t px = std::min<uint32_t>(static_cast<uint32_t>(lu * static_cast<float>(res - 1u)), res - 1u);
                                        const uint32_t py = std::min<uint32_t>(static_cast<uint32_t>(lv * static_cast<float>(res - 1u)), res - 1u);
                                        const size_t pOff = (static_cast<size_t>(py) * res + px) * 4u;
                                        std::array<float, 3> blended{0.0f, 0.0f, 0.0f};
                                        float wSum = 0.0f;
                                        const size_t layerCap = std::min<size_t>(terrain.Layers.size(), 8u);
                                        for (size_t l = 0u; l < layerCap; ++l) {
                                            uint8_t wU8 = 0u;
                                            if (l < 4u && ch.Splat0RGBA.size() == expected) wU8 = ch.Splat0RGBA[pOff + l];
                                            else if (l >= 4u && ch.Splat1RGBA.size() == expected) wU8 = ch.Splat1RGBA[pOff + (l - 4u)];
                                            if (wU8 > 0u) {
                                                const float wf = static_cast<float>(wU8) / 255.0f;
                                                blended[0] += terrain.Layers[l].GroundAlbedoRGB[0] * wf;
                                                blended[1] += terrain.Layers[l].GroundAlbedoRGB[1] * wf;
                                                blended[2] += terrain.Layers[l].GroundAlbedoRGB[2] * wf;
                                                wSum += wf;
                                            }
                                        }
                                        if (wSum > 1e-4f) {
                                            albedo = {blended[0] / wSum, blended[1] / wSum, blended[2] / wSum};
                                        }
                                    }
                                }
                            }

                            bmin[1] = std::min(bmin[1], y - skirtDrop);
                            bmax[1] = std::max(bmax[1], y);
                            SimpleVert sv{};
                            sv.Pos[0] = gxF * terrain.Spacing; sv.Pos[1] = y; sv.Pos[2] = gzF * terrain.Spacing;
                            sv.Nrm[0] = nx; sv.Nrm[1] = ny; sv.Nrm[2] = nz;
                            sv.Tan[0] = tx; sv.Tan[1] = ty; sv.Tan[2] = 0.0f; sv.Tan[3] = 1.0f;
                            sv.UV[0] = u; sv.UV[1] = v;
                            sv.Col[0] = albedo[0]; sv.Col[1] = albedo[1]; sv.Col[2] = albedo[2]; sv.Col[3] = 1.0f;
                            verts.push_back(sv);
                        }
                    }
                    inds.reserve(static_cast<size_t>(Q) * Q * 6u + static_cast<size_t>(Q) * 24u);
                    for (uint32_t qz = 0u; qz < Q; ++qz) {
                        for (uint32_t qx = 0u; qx < Q; ++qx) {
                            const uint32_t i00 = qz * N + qx;
                            inds.push_back(i00); inds.push_back(i00 + N); inds.push_back(i00 + 1u);
                            inds.push_back(i00 + 1u); inds.push_back(i00 + N); inds.push_back(i00 + N + 1u);
                        }
                    }
                    auto appendSkirt = [&](uint32_t top0, uint32_t top1, bool reverse) {
                        const uint32_t s0 = static_cast<uint32_t>(verts.size());
                        SimpleVert v0 = verts[top0];
                        v0.Pos[1] -= skirtDrop;
                        verts.push_back(v0);
                        const uint32_t s1 = static_cast<uint32_t>(verts.size());
                        SimpleVert v1 = verts[top1];
                        v1.Pos[1] -= skirtDrop;
                        verts.push_back(v1);
                        if (!reverse) {
                            inds.push_back(top0); inds.push_back(top1); inds.push_back(s0);
                            inds.push_back(top1); inds.push_back(s1); inds.push_back(s0);
                        } else {
                            inds.push_back(top0); inds.push_back(s0); inds.push_back(top1);
                            inds.push_back(top1); inds.push_back(s0); inds.push_back(s1);
                        }
                    };
                    for (uint32_t qx = 0u; qx < Q; ++qx) {
                        appendSkirt(qx, qx + 1u, false);
                        appendSkirt((N - 1u) * N + qx, (N - 1u) * N + qx + 1u, true);
                    }
                    for (uint32_t qz = 0u; qz < Q; ++qz) {
                        appendSkirt(qz * N, (qz + 1u) * N, true);
                        appendSkirt(qz * N + (N - 1u), (qz + 1u) * N + (N - 1u), false);
                    }
                } else {
                    bmin[1] = terrain.Elevation + terrain.MinHeight;
                    bmax[1] = terrain.Elevation + terrain.MaxHeight;
                }
                const uint32_t vc = static_cast<uint32_t>(verts.size());
                const uint32_t ic = static_cast<uint32_t>(inds.size());
                pushVal(&sx, sizeof(sx));
                pushVal(&sz, sizeof(sz));
                pushVal(bmin, sizeof(bmin));
                pushVal(bmax, sizeof(bmax));
                pushVal(&vc, sizeof(vc));
                pushVal(&ic, sizeof(ic));
                if (vc > 0u) pushVal(verts.data(), verts.size() * sizeof(SimpleVert));
                if (ic > 0u) pushVal(inds.data(), inds.size() * sizeof(uint32_t));
            }
        }

        SectionedBinaryWriter::SectionInput sec{};
        std::memcpy(sec.FourCC, "HLOD", 4u);
        sec.SchemaVersion = 1u;
        sec.Flags = KTDC_SECTION_MANDATORY;
        sec.Data = std::move(hlodPayload);
        std::string wErr;
        if (!SectionedBinaryWriter::Serialize("HLOD", productKey, {sec}, outResult.CookedBytes, 0u, &wErr)) {
            outResult.ErrorMessage = wErr;
            return false;
        }
        outResult.Success = true;
        outResult.SuperChunkCount = sxCount * szCount;
        return true;
    }

} // namespace Kite
