#include "TerrainContainerInternal.hpp"
#include <KiteTerrain/TerrainHLOD.hpp>
#include <algorithm>
#include <cmath>
#include <cstring>

namespace KiteTerrain {
namespace {

using namespace detail;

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
        entries[i].SectionSchemaVersion = sections[i].SchemaVersion;
        entries[i].SectionFlags = sections[i].Flags;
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

std::uint16_t QuantizeHeightU16(float h, float effMin, float effSpan) noexcept {
    const double norm = std::clamp(static_cast<double>(h - effMin) / static_cast<double>(effSpan), 0.0, 1.0);
    return static_cast<std::uint16_t>(std::llround(norm * 65535.0));
}

} // namespace

bool TerrainContainer::SerializeToBytes(const NativeTerrain& terrain,
                                        const Kite::SDK::AssetIOService* assetIO,
                                        std::uint64_t owner,
                                        std::vector<std::uint8_t>& outBytes,
                                        const std::vector<std::uint8_t>* optionalHlodSection) {
    if (!terrain.Valid()) return false;
    const std::uint32_t cxCount = terrain.ChunksX();
    const std::uint32_t czCount = terrain.ChunksZ();
    const std::uint32_t totalChunks = cxCount * czCount;
    if (totalChunks == 0u) return false;

    // Auto-expand quantization range [effMin, effMax] to prevent height clipping beyond static [MinHeight, MaxHeight].
    float effMin = terrain.MinHeight;
    float effMax = terrain.MaxHeight;
    for (float h : terrain.Heights) {
        if (std::isfinite(h)) {
            effMin = std::min(effMin, h);
            effMax = std::max(effMax, h);
        }
    }
    if (effMax - effMin < 1.0f) {
        effMax = effMin + 1.0f;
    }
    const float heightSpan = effMax - effMin;

    const std::uint32_t step = terrain.ChunkSize - 1u;
    const std::uint32_t splatRes = terrain.SplatResolutionPerChunk;
    const std::size_t splatBytes = static_cast<std::size_t>(splatRes) * splatRes * 4u;

    std::vector<ChunkDirectoryEntryPOD> chunkDir(totalChunks);
    std::vector<std::uint8_t> chkhBytes;
    std::vector<std::uint8_t> holeBytes;
    std::vector<std::uint8_t> splaBytes;
    std::vector<std::uint16_t> haloU16(static_cast<std::size_t>(totalChunks) * 4u * terrain.ChunkSize, 0u);

    std::vector<std::uint16_t> chunkU16(static_cast<std::size_t>(terrain.ChunkSize) * terrain.ChunkSize);
    std::vector<std::uint8_t> holeBits;
    std::vector<std::uint8_t> compressedScratch;
    std::vector<std::uint8_t> splatDefault;

    auto readGlobalH = [&](std::int64_t gx, std::int64_t gz) noexcept -> float {
        if (terrain.Heights.empty()) return 0.0f;
        const std::uint32_t cx = static_cast<std::uint32_t>(std::clamp<std::int64_t>(gx, 0, terrain.Width - 1u));
        const std::uint32_t cz = static_cast<std::uint32_t>(std::clamp<std::int64_t>(gz, 0, terrain.Depth - 1u));
        return terrain.Heights[static_cast<std::size_t>(cz) * terrain.Width + cx];
    };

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
                    chunkU16[static_cast<std::size_t>(lz) * terrain.ChunkSize + lx] =
                        QuantizeHeightU16(h, effMin, heightSpan);
                }
            }
            dir.ChunkMinY = cMinY;
            dir.ChunkMaxY = cMaxY;

            // Fixed-stride 1-vertex neighbor halo record [West, East, South, North] for seamless streamed normals.
            const std::size_t haloBase = static_cast<std::size_t>(chunkIdx) * 4u * terrain.ChunkSize;
            const std::int64_t endX = std::min<std::int64_t>(static_cast<std::int64_t>(baseX) + step, terrain.Width - 1u);
            const std::int64_t endZ = std::min<std::int64_t>(static_cast<std::int64_t>(baseZ) + step, terrain.Depth - 1u);
            for (std::uint32_t i = 0u; i < terrain.ChunkSize; ++i) {
                const std::int64_t gz = std::min<std::int64_t>(static_cast<std::int64_t>(baseZ) + i, terrain.Depth - 1u);
                const std::int64_t gx = std::min<std::int64_t>(static_cast<std::int64_t>(baseX) + i, terrain.Width - 1u);
                haloU16[haloBase + 0u * terrain.ChunkSize + i] = QuantizeHeightU16(readGlobalH(static_cast<std::int64_t>(baseX) - 1, gz), effMin, heightSpan);
                haloU16[haloBase + 1u * terrain.ChunkSize + i] = QuantizeHeightU16(readGlobalH(endX + 1, gz), effMin, heightSpan);
                haloU16[haloBase + 2u * terrain.ChunkSize + i] = QuantizeHeightU16(readGlobalH(gx, static_cast<std::int64_t>(baseZ) - 1), effMin, heightSpan);
                haloU16[haloBase + 3u * terrain.ChunkSize + i] = QuantizeHeightU16(readGlobalH(gx, endZ + 1), effMin, heightSpan);
            }

            bool hComp = false;
            TryCompressChunk(assetIO, owner, chunkU16.data(), chunkU16.size() * sizeof(std::uint16_t),
                             compressedScratch, hComp);
            dir.HeightOffset = static_cast<std::uint32_t>(chkhBytes.size());
            dir.HeightStoredSize = static_cast<std::uint32_t>(compressedScratch.size());
            dir.HeightUncompressedSize = static_cast<std::uint32_t>(chunkU16.size() * sizeof(std::uint16_t));
            dir.HeightCompressed = hComp ? 1u : 0u;
            chkhBytes.insert(chkhBytes.end(), compressedScratch.begin(), compressedScratch.end());

            const std::uint32_t qSide = terrain.ChunkSize - 1u;
            const std::uint32_t bitBytes = (qSide * qSide + 7u) / 8u;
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

            const auto* chunkPtr = (chunkIdx < terrain.Chunks.size()) ? &terrain.Chunks[chunkIdx] : nullptr;
            const std::uint8_t* srcSplat0 = (chunkPtr && chunkPtr->Splat0RGBA.size() == splatBytes)
                ? chunkPtr->Splat0RGBA.data() : nullptr;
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
                ? chunkPtr->Splat1RGBA.data() : nullptr;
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
    meta.MinHeight = effMin;
    meta.MaxHeight = effMax;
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

    std::vector<SectionInput> sections;
    sections.reserve(7u);
    auto pushSec = [&](const char fcc[4], std::uint32_t ver, std::uint32_t flags, std::vector<std::uint8_t> data) {
        SectionInput s{};
        std::memcpy(s.FourCC, fcc, 4u);
        s.SchemaVersion = ver;
        s.Flags = flags;
        s.Data = std::move(data);
        sections.push_back(std::move(s));
    };

    pushSec("META", 1u, kTerrSectionMandatory, std::move(metaBytes));
    pushSec("CHKH", 1u, kTerrSectionMandatory, std::move(chkhBytes));
    pushSec("HOLE", 1u, kTerrSectionMandatory, std::move(holeBytes));
    pushSec("SPLA", 1u, kTerrSectionMandatory, std::move(splaBytes));

    if (!haloU16.empty()) {
        std::vector<std::uint8_t> haloRaw(haloU16.size() * sizeof(std::uint16_t));
        std::memcpy(haloRaw.data(), haloU16.data(), haloRaw.size());
        pushSec("HALO", 1u, kTerrSectionOptionalFallback, std::move(haloRaw));
    }

    if (terrain.LayerStack.Initialized || !terrain.LayerStack.EditLayers.empty()) {
        std::vector<std::uint8_t> layrPayload;
        const std::vector<float>& baseH =
            (terrain.LayerStack.Initialized && terrain.LayerStack.BaseHeights.size() == terrain.Heights.size())
                ? terrain.LayerStack.BaseHeights : terrain.Heights;
        std::vector<std::uint8_t> baseHCompressedBytes;
        bool baseHCompressed = false;
        TryCompressChunk(assetIO, owner, baseH.data(), baseH.size() * sizeof(float), baseHCompressedBytes, baseHCompressed);

        const bool hasBaseSplats =
            (terrain.LayerStack.BaseSplat0.size() == totalChunks &&
             terrain.LayerStack.BaseSplat1.size() == totalChunks);

        TerrLayrHeaderPOD lhdr{};
        lhdr.ActiveLayerId = terrain.LayerStack.ActiveLayerId;
        lhdr.NextLayerId = std::max(1u, terrain.LayerStack.NextLayerId);
        lhdr.EditLayerCount = static_cast<std::uint32_t>(terrain.LayerStack.EditLayers.size());
        lhdr.BaseHeightStoredSize = static_cast<std::uint32_t>(baseHCompressedBytes.size());
        lhdr.BaseHeightUncompressedSize = static_cast<std::uint32_t>(baseH.size() * sizeof(float));
        lhdr.BaseHeightCompressed = baseHCompressed ? 1u : 0u;
        lhdr.HasBaseSplats = hasBaseSplats ? 1u : 0u;
        AppendPod(layrPayload, &lhdr, sizeof(lhdr));
        if (!baseHCompressedBytes.empty()) {
            AppendPod(layrPayload, baseHCompressedBytes.data(), baseHCompressedBytes.size());
        }

        if (hasBaseSplats) {
            for (std::uint32_t ci = 0u; ci < totalChunks; ++ci) {
                std::vector<std::uint8_t> sBuf;
                bool sComp = false;
                auto appendSplat = [&](const std::vector<std::uint8_t>& sp) {
                    TryCompressChunk(assetIO, owner, sp.data(), sp.size(), sBuf, sComp);
                    const std::uint32_t sz = static_cast<std::uint32_t>(sBuf.size());
                    const std::uint32_t uncomp = static_cast<std::uint32_t>(sp.size());
                    const std::uint8_t c = sComp ? 1u : 0u;
                    AppendPod(layrPayload, &sz, sizeof(sz));
                    AppendPod(layrPayload, &uncomp, sizeof(uncomp));
                    AppendPod(layrPayload, &c, sizeof(c));
                    if (!sBuf.empty()) AppendPod(layrPayload, sBuf.data(), sBuf.size());
                };
                appendSplat(terrain.LayerStack.BaseSplat0[ci]);
                appendSplat(terrain.LayerStack.BaseSplat1[ci]);
            }
        }

        for (const auto& layer : terrain.LayerStack.EditLayers) {
            AppendStr(layrPayload, layer.Name);
            TerrLayrEntryHeaderPOD le{};
            le.LayerId = layer.LayerId;
            le.Kind = static_cast<std::uint8_t>(layer.Kind);
            le.BlendMode = static_cast<std::uint8_t>(layer.BlendMode);
            le.Opacity = layer.Opacity;
            le.Flags = layer.Flags;
            le.LinkedSplineUUID = layer.LinkedSplineUUID;
            le.CarveEmbankmentWidth = layer.CarveEmbankmentWidth;
            le.CarveRoadLayerIndex = layer.CarveRoadLayerIndex;
            le.CarveHeightOffset = layer.CarveHeightOffset;
            le.HeightTileCount = static_cast<std::uint32_t>(layer.HeightTiles.size());
            le.SplatTileCount = static_cast<std::uint32_t>(layer.SplatTiles.size());
            AppendPod(layrPayload, &le, sizeof(le));

            std::vector<std::uint32_t> hKeys;
            for (const auto& [cid, _] : layer.HeightTiles) hKeys.push_back(cid);
            std::sort(hKeys.begin(), hKeys.end());
            for (std::uint32_t cid : hKeys) {
                const auto& tile = layer.HeightTiles.at(cid);
                std::vector<std::uint8_t> vBuf, mBuf;
                bool vComp = false, mComp = false;
                TryCompressChunk(assetIO, owner, tile.Values.data(), tile.Values.size() * sizeof(float), vBuf, vComp);
                TryCompressChunk(assetIO, owner, tile.Masks.data(), tile.Masks.size(), mBuf, mComp);
                const std::uint32_t vCount = static_cast<std::uint32_t>(tile.Values.size());
                const std::uint32_t mCount = static_cast<std::uint32_t>(tile.Masks.size());
                const std::uint32_t vStored = static_cast<std::uint32_t>(vBuf.size());
                const std::uint32_t mStored = static_cast<std::uint32_t>(mBuf.size());
                const std::uint8_t vc = vComp ? 1u : 0u, mc = mComp ? 1u : 0u;
                AppendPod(layrPayload, &cid, sizeof(cid));
                AppendPod(layrPayload, &vCount, sizeof(vCount));
                AppendPod(layrPayload, &mCount, sizeof(mCount));
                AppendPod(layrPayload, &vStored, sizeof(vStored));
                AppendPod(layrPayload, &vc, sizeof(vc));
                AppendPod(layrPayload, &mStored, sizeof(mStored));
                AppendPod(layrPayload, &mc, sizeof(mc));
                if (!vBuf.empty()) AppendPod(layrPayload, vBuf.data(), vBuf.size());
                if (!mBuf.empty()) AppendPod(layrPayload, mBuf.data(), mBuf.size());
            }

            std::vector<std::uint32_t> sKeys;
            for (const auto& [cid, _] : layer.SplatTiles) sKeys.push_back(cid);
            std::sort(sKeys.begin(), sKeys.end());
            for (std::uint32_t cid : sKeys) {
                const auto& tile = layer.SplatTiles.at(cid);
                std::vector<std::uint8_t> wBuf, mBuf;
                bool wComp = false, mComp = false;
                TryCompressChunk(assetIO, owner, tile.TargetWeights8.data(), tile.TargetWeights8.size(), wBuf, wComp);
                TryCompressChunk(assetIO, owner, tile.Mask.data(), tile.Mask.size(), mBuf, mComp);
                const std::uint32_t wLen = static_cast<std::uint32_t>(tile.TargetWeights8.size());
                const std::uint32_t mLen = static_cast<std::uint32_t>(tile.Mask.size());
                const std::uint32_t wStored = static_cast<std::uint32_t>(wBuf.size());
                const std::uint32_t mStored = static_cast<std::uint32_t>(mBuf.size());
                const std::uint8_t wc = wComp ? 1u : 0u, mc = mComp ? 1u : 0u;
                AppendPod(layrPayload, &cid, sizeof(cid));
                AppendPod(layrPayload, &wLen, sizeof(wLen));
                AppendPod(layrPayload, &mLen, sizeof(mLen));
                AppendPod(layrPayload, &wStored, sizeof(wStored));
                AppendPod(layrPayload, &wc, sizeof(wc));
                AppendPod(layrPayload, &mStored, sizeof(mStored));
                AppendPod(layrPayload, &mc, sizeof(mc));
                if (!wBuf.empty()) AppendPod(layrPayload, wBuf.data(), wBuf.size());
                if (!mBuf.empty()) AppendPod(layrPayload, mBuf.data(), mBuf.size());
            }
        }
        pushSec("LAYR", 2u, 0u, std::move(layrPayload));
    }

    if (optionalHlodSection && !optionalHlodSection->empty()) {
        pushSec("HLOD", 1u, 0u, *optionalHlodSection);
    }

    // TERR v3 Compact R16_UNORM Height-Page Atlas ('HPGS') for O(page) streaming / GPU heightfield upload
    if (!terrain.Heights.empty() && terrain.Width >= 2u && terrain.Depth >= 2u) {
        const std::uint32_t pageTileSize = 128u;
        const std::uint32_t pTilesX = (terrain.Width + pageTileSize - 1u) / pageTileSize;
        const std::uint32_t pTilesZ = (terrain.Depth + pageTileSize - 1u) / pageTileSize;
        const std::uint32_t pageCount = pTilesX * pTilesZ;
        TerrHpgsHeaderPOD hpgsHdr{};
        hpgsHdr.TileSize = pageTileSize;
        hpgsHdr.TilesX = pTilesX;
        hpgsHdr.TilesZ = pTilesZ;
        hpgsHdr.PageCount = pageCount;
        hpgsHdr.Width = terrain.Width;
        hpgsHdr.Depth = terrain.Depth;
        hpgsHdr.MinHeight = effMin;
        hpgsHdr.MaxHeight = effMax;

        std::vector<TerrHpgsPageEntryPOD> pageDir(pageCount);
        std::vector<std::uint8_t> pageDataBlob;
        std::vector<std::uint16_t> pageU16;
        for (std::uint32_t tz = 0u; tz < pTilesZ; ++tz) {
            for (std::uint32_t tx = 0u; tx < pTilesX; ++tx) {
                const std::uint32_t pi = tz * pTilesX + tx;
                const std::uint32_t px0 = tx * pageTileSize;
                const std::uint32_t pz0 = tz * pageTileSize;
                const std::uint32_t pw = std::min(pageTileSize, terrain.Width - px0);
                const std::uint32_t ph = std::min(pageTileSize, terrain.Depth - pz0);
                pageU16.resize(static_cast<std::size_t>(pw) * ph);
                float pMinY = 1e20f;
                float pMaxY = -1e20f;
                for (std::uint32_t lz = 0u; lz < ph; ++lz) {
                    const std::size_t srcRow = static_cast<std::size_t>(pz0 + lz) * terrain.Width + px0;
                    const std::size_t dstRow = static_cast<std::size_t>(lz) * pw;
                    for (std::uint32_t lx = 0u; lx < pw; ++lx) {
                        const float h = terrain.Heights[srcRow + lx];
                        pMinY = std::min(pMinY, h);
                        pMaxY = std::max(pMaxY, h);
                        pageU16[dstRow + lx] = QuantizeHeightU16(h, effMin, heightSpan);
                    }
                }
                bool pComp = false;
                TryCompressChunk(assetIO, owner, pageU16.data(), pageU16.size() * sizeof(std::uint16_t),
                                 compressedScratch, pComp);
                auto& pe = pageDir[pi];
                pe.DataOffset = static_cast<std::uint32_t>(pageDataBlob.size());
                pe.StoredSize = static_cast<std::uint32_t>(compressedScratch.size());
                pe.UncompressedSize = static_cast<std::uint32_t>(pageU16.size() * sizeof(std::uint16_t));
                pe.PixelWidth = static_cast<std::uint16_t>(pw);
                pe.PixelHeight = static_cast<std::uint16_t>(ph);
                pe.Compressed = pComp ? 1u : 0u;
                pe.MinY = pMinY;
                pe.MaxY = pMaxY;
                pageDataBlob.insert(pageDataBlob.end(), compressedScratch.begin(), compressedScratch.end());
            }
        }

        std::vector<std::uint8_t> hpgsPayload;
        hpgsPayload.reserve(sizeof(hpgsHdr) + pageDir.size() * sizeof(TerrHpgsPageEntryPOD) + pageDataBlob.size());
        AppendPod(hpgsPayload, &hpgsHdr, sizeof(hpgsHdr));
        AppendPod(hpgsPayload, pageDir.data(), pageDir.size() * sizeof(TerrHpgsPageEntryPOD));
        if (!pageDataBlob.empty()) {
            AppendPod(hpgsPayload, pageDataBlob.data(), pageDataBlob.size());
        }
        pushSec("HPGS", 3u, 0u, std::move(hpgsPayload));
    }

    // TERR v3 Clipmap & Real-Time Deformation config ('CLIP')
    {
        TerrClipHeaderPOD clipHdr{};
        clipHdr.RenderMode = static_cast<std::uint8_t>(terrain.RenderMode);
        clipHdr.ClipmapEnabled = terrain.ClipmapConfig.Enabled ? 1u : 0u;
        clipHdr.HeightFormat = static_cast<std::uint8_t>(terrain.ClipmapConfig.HeightFormat);
        clipHdr.AtlasTileSize = terrain.ClipmapConfig.AtlasTileSize;
        clipHdr.AtlasTilesPerSide = terrain.ClipmapConfig.AtlasTilesPerSide;
        clipHdr.ClipmapRings = terrain.ClipmapConfig.ClipmapRings;
        clipHdr.DeformResolution = terrain.ClipmapConfig.DeformResolution;
        clipHdr.MaxPhysicsPatchesPerStep = terrain.ClipmapConfig.MaxPhysicsPatchesPerStep;
        clipHdr.BaseCellMeters = terrain.ClipmapConfig.BaseCellMeters;
        clipHdr.ClipmapRadiusMeters = terrain.ClipmapConfig.ClipmapRadiusMeters;
        clipHdr.DeformGridMeters = terrain.ClipmapConfig.DeformGridMeters;
        clipHdr.CollisionDeformThreshold = terrain.ClipmapConfig.CollisionDeformThreshold;
        clipHdr.RTProxyRadiusMeters = terrain.ClipmapConfig.RTProxyRadiusMeters;
        std::vector<std::uint8_t> clipPayload(sizeof(clipHdr));
        std::memcpy(clipPayload.data(), &clipHdr, sizeof(clipHdr));
        pushSec("CLIP", 3u, 0u, std::move(clipPayload));
    }

    // M51 Linked Engine Material & Relief Metadata ('M51L')
    {
        std::vector<std::uint8_t> m51Payload;
        const std::uint32_t lc = static_cast<std::uint32_t>(terrain.Layers.size());
        AppendPod(m51Payload, &lc, sizeof(lc));
        for (const auto& l : terrain.Layers) {
            AppendStr(m51Payload, l.MaterialPath);
            AppendStr(m51Payload, l.HeightPath);
            AppendStr(m51Payload, l.DetailNormalPath);
            const std::uint8_t syncByte = l.SyncFromMaterialAsset ? 1u : 0u;
            AppendPod(m51Payload, &syncByte, sizeof(syncByte));
            AppendPod(m51Payload, &l.NormalStrength, sizeof(l.NormalStrength));
            AppendPod(m51Payload, &l.HeightScale, sizeof(l.HeightScale));
            AppendPod(m51Payload, &l.DisplacementMagnitude, sizeof(l.DisplacementMagnitude));
            AppendPod(m51Payload, &l.DisplacementCenter, sizeof(l.DisplacementCenter));
            AppendPod(m51Payload, &l.ReliefMode, sizeof(l.ReliefMode));
        }
        pushSec("M51L", 1u, kTerrSectionOptionalFallback, std::move(m51Payload));
    }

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

            if (!TryDecompressChunk(assetIO, owner, splaBase + dir.Splat0Offset, dir.Splat0StoredSize,
                                    splatBytes, dir.Splat0Compressed != 0u, parsed.Chunks[chunkIdx].Splat0RGBA) ||
                !TryDecompressChunk(assetIO, owner, splaBase + dir.Splat1Offset, dir.Splat1StoredSize,
                                    splatBytes, dir.Splat1Compressed != 0u, parsed.Chunks[chunkIdx].Splat1RGBA)) {
                return false;
            }
        }
    }

    if (const auto* secLayr = FindEntry(entries, count, "LAYR"); secLayr && secLayr->Size64 >= sizeof(TerrLayrHeaderPOD)) {
        const std::uint8_t* lCur = bytes + secLayr->Offset64;
        const std::uint8_t* lEnd = lCur + secLayr->Size64;
        TerrLayrHeaderPOD lhdr{};
        if (!ReadPod(lCur, lEnd, &lhdr, sizeof(lhdr)) || lhdr.Magic != 0x4C415952u || lhdr.FormatVersion != 2u) {
            return false;
        }
        if (lhdr.BaseHeightStoredSize > static_cast<std::size_t>(lEnd - lCur)) return false;
        const std::size_t expectedBaseBytes = parsed.Heights.size() * sizeof(float);
        if (lhdr.BaseHeightUncompressedSize != expectedBaseBytes) return false;
        std::vector<std::uint8_t> baseHBytes;
        if (!TryDecompressChunk(assetIO, owner, lCur, lhdr.BaseHeightStoredSize, expectedBaseBytes,
                                lhdr.BaseHeightCompressed != 0u, baseHBytes) ||
            baseHBytes.size() != expectedBaseBytes) {
            return false;
        }
        lCur += lhdr.BaseHeightStoredSize;
        parsed.LayerStack.BaseHeights.resize(parsed.Heights.size());
        std::memcpy(parsed.LayerStack.BaseHeights.data(), baseHBytes.data(), expectedBaseBytes);
        parsed.LayerStack.Initialized = true;
        parsed.LayerStack.ActiveLayerId = lhdr.ActiveLayerId;
        parsed.LayerStack.NextLayerId = std::max(1u, lhdr.NextLayerId);

        if (lhdr.HasBaseSplats != 0u) {
            parsed.LayerStack.BaseSplat0.resize(totalChunks);
            parsed.LayerStack.BaseSplat1.resize(totalChunks);
            for (std::uint32_t ci = 0u; ci < totalChunks; ++ci) {
                auto readBaseSplat = [&](std::vector<std::uint8_t>& outSp) -> bool {
                    std::uint32_t sz = 0u, uncomp = 0u;
                    std::uint8_t c = 0u;
                    if (!ReadPod(lCur, lEnd, &sz, sizeof(sz)) ||
                        !ReadPod(lCur, lEnd, &uncomp, sizeof(uncomp)) ||
                        !ReadPod(lCur, lEnd, &c, sizeof(c)) ||
                        sz > static_cast<std::size_t>(lEnd - lCur)) {
                        return false;
                    }
                    if (!TryDecompressChunk(assetIO, owner, lCur, sz, uncomp, c != 0u, outSp)) return false;
                    lCur += sz;
                    return true;
                };
                if (!readBaseSplat(parsed.LayerStack.BaseSplat0[ci]) ||
                    !readBaseSplat(parsed.LayerStack.BaseSplat1[ci])) {
                    return false;
                }
            }
        }

        parsed.LayerStack.EditLayers.resize(lhdr.EditLayerCount);
        for (std::uint32_t li = 0u; li < lhdr.EditLayerCount; ++li) {
            auto& layer = parsed.LayerStack.EditLayers[li];
            TerrLayrEntryHeaderPOD le{};
            if (!ReadStr(lCur, lEnd, layer.Name) || !ReadPod(lCur, lEnd, &le, sizeof(le))) return false;
            layer.LayerId = le.LayerId;
            layer.Kind = static_cast<TerrainEditLayerKind>(le.Kind);
            layer.BlendMode = static_cast<TerrainLayerBlendMode>(le.BlendMode);
            layer.Opacity = le.Opacity;
            layer.Flags = le.Flags;
            layer.LinkedSplineUUID = le.LinkedSplineUUID;
            layer.CarveEmbankmentWidth = le.CarveEmbankmentWidth;
            layer.CarveRoadLayerIndex = le.CarveRoadLayerIndex;
            layer.CarveHeightOffset = le.CarveHeightOffset;

            for (std::uint32_t ti = 0u; ti < le.HeightTileCount; ++ti) {
                std::uint32_t cid = 0u, vCount = 0u, mCount = 0u, vStored = 0u, mStored = 0u;
                std::uint8_t vc = 0u, mc = 0u;
                if (!ReadPod(lCur, lEnd, &cid, sizeof(cid)) || !ReadPod(lCur, lEnd, &vCount, sizeof(vCount)) ||
                    !ReadPod(lCur, lEnd, &mCount, sizeof(mCount)) || !ReadPod(lCur, lEnd, &vStored, sizeof(vStored)) ||
                    !ReadPod(lCur, lEnd, &vc, sizeof(vc)) || !ReadPod(lCur, lEnd, &mStored, sizeof(mStored)) ||
                    !ReadPod(lCur, lEnd, &mc, sizeof(mc)) ||
                    static_cast<std::size_t>(vStored) + mStored > static_cast<std::size_t>(lEnd - lCur)) {
                    return false;
                }
                std::vector<std::uint8_t> vRaw, mRaw;
                if (!TryDecompressChunk(assetIO, owner, lCur, vStored, static_cast<std::size_t>(vCount) * sizeof(float), vc != 0u, vRaw)) return false;
                lCur += vStored;
                if (!TryDecompressChunk(assetIO, owner, lCur, mStored, mCount, mc != 0u, mRaw)) return false;
                lCur += mStored;
                TerrainChunkHeightTile tile{};
                tile.ChunkIndex = cid;
                tile.Values.resize(vCount);
                if (!vRaw.empty()) std::memcpy(tile.Values.data(), vRaw.data(), vRaw.size());
                tile.Masks = std::move(mRaw);
                layer.HeightTiles[cid] = std::move(tile);
            }

            for (std::uint32_t ti = 0u; ti < le.SplatTileCount; ++ti) {
                std::uint32_t cid = 0u, wLen = 0u, mLen = 0u, wStored = 0u, mStored = 0u;
                std::uint8_t wc = 0u, mc = 0u;
                if (!ReadPod(lCur, lEnd, &cid, sizeof(cid)) || !ReadPod(lCur, lEnd, &wLen, sizeof(wLen)) ||
                    !ReadPod(lCur, lEnd, &mLen, sizeof(mLen)) || !ReadPod(lCur, lEnd, &wStored, sizeof(wStored)) ||
                    !ReadPod(lCur, lEnd, &wc, sizeof(wc)) || !ReadPod(lCur, lEnd, &mStored, sizeof(mStored)) ||
                    !ReadPod(lCur, lEnd, &mc, sizeof(mc)) ||
                    static_cast<std::size_t>(wStored) + mStored > static_cast<std::size_t>(lEnd - lCur)) {
                    return false;
                }
                std::vector<std::uint8_t> wRaw, mRaw;
                if (!TryDecompressChunk(assetIO, owner, lCur, wStored, wLen, wc != 0u, wRaw)) return false;
                lCur += wStored;
                if (!TryDecompressChunk(assetIO, owner, lCur, mStored, mLen, mc != 0u, mRaw)) return false;
                lCur += mStored;
                TerrainChunkSplatTile tile{};
                tile.ChunkIndex = cid;
                tile.TargetWeights8 = std::move(wRaw);
                tile.Mask = std::move(mRaw);
                layer.SplatTiles[cid] = std::move(tile);
            }
        }
        parsed.LayerStack.RecompositeAll(parsed);
    } else {
        parsed.LayerStack.EnsureBaseCaptured(parsed);
    }

    parsed.DataPath = outTerrain.DataPath;
    parsed.AssetPath = outTerrain.AssetPath;
    if (parsed.MaterialPath.empty() && !outTerrain.MaterialPath.empty()) {
        parsed.MaterialPath = outTerrain.MaterialPath;
    }
    if (const auto* secClip = FindEntry(entries, count, "CLIP"); secClip && secClip->Size64 >= sizeof(TerrClipHeaderPOD)) {
        const std::uint8_t* cCur = bytes + secClip->Offset64;
        const std::uint8_t* cEnd = cCur + secClip->Size64;
        TerrClipHeaderPOD ch{};
        if (ReadPod(cCur, cEnd, &ch, sizeof(ch)) && ch.Magic == 0x50494C43u && ch.FormatVersion == 3u) {
            parsed.RenderMode = (ch.RenderMode == 1u)
                ? NativeTerrain::RenderModeKind::GPUHeightfieldClipmap
                : NativeTerrain::RenderModeKind::MeshLODOrNanite;
            parsed.ClipmapConfig.Enabled = (ch.ClipmapEnabled != 0u);
            parsed.ClipmapConfig.HeightFormat = (ch.HeightFormat == 1u)
                ? NativeTerrain::ClipmapAtlasFormatKind::R32_FLOAT
                : NativeTerrain::ClipmapAtlasFormatKind::R16_UNORM;
            parsed.ClipmapConfig.AtlasTileSize = std::clamp(ch.AtlasTileSize, 32u, 512u);
            parsed.ClipmapConfig.AtlasTilesPerSide = std::clamp(ch.AtlasTilesPerSide, 1u, 16u);
            parsed.ClipmapConfig.ClipmapRings = std::clamp(ch.ClipmapRings, 1u, 16u);
            parsed.ClipmapConfig.DeformResolution = std::clamp(ch.DeformResolution, 128u, 2048u);
            parsed.ClipmapConfig.MaxPhysicsPatchesPerStep = std::clamp(ch.MaxPhysicsPatchesPerStep, 1u, 64u);
            parsed.ClipmapConfig.BaseCellMeters = std::max(0.0625f, ch.BaseCellMeters);
            parsed.ClipmapConfig.ClipmapRadiusMeters = std::max(64.0f, ch.ClipmapRadiusMeters);
            parsed.ClipmapConfig.DeformGridMeters = std::max(16.0f, ch.DeformGridMeters);
            parsed.ClipmapConfig.CollisionDeformThreshold = std::max(0.005f, ch.CollisionDeformThreshold);
            parsed.ClipmapConfig.RTProxyRadiusMeters = std::max(0.0f, ch.RTProxyRadiusMeters);
        }
    }
    if (const auto* secM51 = FindEntry(entries, count, "M51L"); secM51 && secM51->Size64 >= sizeof(std::uint32_t)) {
        const std::uint8_t* mCur = bytes + secM51->Offset64;
        const std::uint8_t* mEnd = mCur + secM51->Size64;
        std::uint32_t lc = 0u;
        if (ReadPod(mCur, mEnd, &lc, sizeof(lc))) {
            const std::uint32_t readN = std::min<std::uint32_t>(lc, static_cast<std::uint32_t>(parsed.Layers.size()));
            for (std::uint32_t i = 0u; i < readN; ++i) {
                auto& l = parsed.Layers[i];
                std::uint8_t syncByte = 1u;
                if (!ReadStr(mCur, mEnd, l.MaterialPath) ||
                    !ReadStr(mCur, mEnd, l.HeightPath) ||
                    !ReadStr(mCur, mEnd, l.DetailNormalPath) ||
                    !ReadPod(mCur, mEnd, &syncByte, sizeof(syncByte)) ||
                    !ReadPod(mCur, mEnd, &l.NormalStrength, sizeof(l.NormalStrength)) ||
                    !ReadPod(mCur, mEnd, &l.HeightScale, sizeof(l.HeightScale)) ||
                    !ReadPod(mCur, mEnd, &l.DisplacementMagnitude, sizeof(l.DisplacementMagnitude)) ||
                    !ReadPod(mCur, mEnd, &l.DisplacementCenter, sizeof(l.DisplacementCenter)) ||
                    !ReadPod(mCur, mEnd, &l.ReliefMode, sizeof(l.ReliefMode))) {
                    break;
                }
                l.SyncFromMaterialAsset = (syncByte != 0u);
            }
        }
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
                                        std::uint64_t owner,
                                        const std::vector<std::uint8_t>* optionalHlodSection) {
    if (!projectRelativePath || projectRelativePath[0] == '\0' || !assetIO || !assetIO->WriteProjectBinary || owner == 0u) {
        return false;
    }
    std::vector<std::uint8_t> bytes;
    if (!SerializeToBytes(terrain, assetIO, owner, bytes, optionalHlodSection) || bytes.empty()) return false;
    return assetIO->WriteProjectBinary(assetIO->User, owner, projectRelativePath, bytes.data(), bytes.size()) ==
           Kite::SDK::AssetIOStatus::Ok;
}

bool TerrainContainer::SerializeToBytesWithHlod(const NativeTerrain& terrain,
                                                 const Kite::SDK::AssetIOService* assetIO,
                                                 std::uint64_t owner,
                                                 std::vector<std::uint8_t>& outBytes) {
    outBytes.clear();
    std::vector<std::uint8_t> baseBytes;
    if (!SerializeToBytes(terrain, assetIO, owner, baseBytes, nullptr)) return false;

    const TerrKTDCSectionEntry* entries = nullptr;
    std::uint32_t count = 0u;
    if (!ValidateKTDCSections(baseBytes.data(), baseBytes.size(), entries, count)) return false;
    const auto* secChkh = FindEntry(entries, count, "CHKH");
    const auto* secLayr = FindEntry(entries, count, "LAYR");
    if (!secChkh) return false;

    const auto hash = TerrainHlodSet::ComputeSha256Concat(
        baseBytes.data() + secChkh->Offset64,
        static_cast<std::size_t>(secChkh->Size64),
        secLayr ? (baseBytes.data() + secLayr->Offset64) : nullptr,
        secLayr ? static_cast<std::size_t>(secLayr->Size64) : 0u);

    TerrainHlodSet hlod;
    if (!hlod.BuildFromTerrain(terrain, hash)) return false;
    std::vector<std::uint8_t> hlodBytes;
    if (!hlod.SerializeSection(hlodBytes) || hlodBytes.empty()) return false;
    return SerializeToBytes(terrain, assetIO, owner, outBytes, &hlodBytes);
}

bool TerrainContainer::SaveToVfsProjectWithHlod(const char* projectRelativePath,
                                                 const NativeTerrain& terrain,
                                                 const Kite::SDK::AssetIOService* assetIO,
                                                 std::uint64_t owner) {
    if (!projectRelativePath || projectRelativePath[0] == '\0' || !assetIO || !assetIO->WriteProjectBinary || owner == 0u) {
        return false;
    }
    std::vector<std::uint8_t> bytes;
    if (!SerializeToBytesWithHlod(terrain, assetIO, owner, bytes) || bytes.empty()) return false;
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

} // namespace KiteTerrain
