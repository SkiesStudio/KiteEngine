#include <KiteTerrain/TerrainHeightmapIO.hpp>
#include <algorithm>
#include <cmath>
#include <vector>

namespace KiteTerrain {
namespace {

bool ReadAllVfsBytes(const Kite::SDK::AssetIOService* assetIO,
                     std::uint64_t owner,
                     const char* virtualPath,
                     std::vector<std::uint8_t>& outBytes) {
    outBytes.clear();
    if (!assetIO || !assetIO->ReadVfsBinary || !virtualPath || virtualPath[0] == '\0' || owner == 0u) {
        return false;
    }
    return assetIO->ReadVfsBinary(
               assetIO->User, owner, virtualPath,
               [](void* u, const void* data, std::uint64_t size) -> bool {
                   auto* dst = static_cast<std::vector<std::uint8_t>*>(u);
                   if (size > 0ull && data) {
                       const auto* b = static_cast<const std::uint8_t*>(data);
                       dst->assign(b, b + size);
                   }
                   return true;
               },
               &outBytes) == Kite::SDK::AssetIOStatus::Ok &&
           !outBytes.empty();
}

} // namespace

bool TerrainHeightmapIO::ImportHeightmapPng16(const Kite::SDK::AssetIOService* assetIO,
                                              std::uint64_t owner,
                                              const char* virtualPath,
                                              float minHeight,
                                              float maxHeight,
                                              NativeTerrain& ioTerrain) {
    if (!assetIO || !assetIO->DecodeImage16 || !std::isfinite(minHeight) || !std::isfinite(maxHeight) ||
        maxHeight <= minHeight) {
        return false;
    }
    std::vector<std::uint8_t> encoded;
    if (!ReadAllVfsBytes(assetIO, owner, virtualPath, encoded)) return false;

    struct Capture {
        std::uint32_t W = 0u;
        std::uint32_t H = 0u;
        std::uint32_t C = 0u;
        std::vector<std::uint16_t> Pixels;
    } cap{};

    const auto status = assetIO->DecodeImage16(
        assetIO->User, owner, encoded.data(), encoded.size(), 1u,
        [](void* u, std::uint32_t w, std::uint32_t h, std::uint32_t ch,
           const std::uint16_t* px, std::uint64_t samples) -> bool {
            auto* dst = static_cast<Capture*>(u);
            if (!px || w < 2u || h < 2u || ch == 0u || samples < static_cast<std::uint64_t>(w) * h) {
                return false;
            }
            dst->W = w;
            dst->H = h;
            dst->C = ch;
            dst->Pixels.assign(px, px + samples);
            return true;
        },
        &cap);
    if (status != Kite::SDK::AssetIOStatus::Ok || cap.W < 2u || cap.H < 2u || cap.W > 8192u || cap.H > 8192u) {
        return false;
    }

    ioTerrain.Width = cap.W;
    ioTerrain.Depth = cap.H;
    ioTerrain.MinHeight = minHeight;
    ioTerrain.MaxHeight = maxHeight;
    ioTerrain.EnsureRuntimeStorage(true);

    const float span = maxHeight - minHeight;
    for (std::uint32_t z = 0u; z < cap.H; ++z) {
        for (std::uint32_t x = 0u; x < cap.W; ++x) {
            const std::size_t idx = static_cast<std::size_t>(z) * cap.W + x;
            const std::uint16_t s = cap.Pixels[idx * cap.C];
            ioTerrain.Heights[idx] = minHeight + (static_cast<float>(s) / 65535.0f) * span;
        }
    }
    ioTerrain.MarkAllChunksDirty(0x3u);
    return true;
}

bool TerrainHeightmapIO::ExportHeightmapPng16(const Kite::SDK::AssetIOService* assetIO,
                                              std::uint64_t owner,
                                              const char* projectRelativePath,
                                              const NativeTerrain& terrain) {
    if (!assetIO || !assetIO->EncodePng16 || !assetIO->WriteProjectBinary ||
        !projectRelativePath || projectRelativePath[0] == '\0' || !terrain.Valid() ||
        terrain.Heights.size() != static_cast<std::size_t>(terrain.Width) * terrain.Depth) {
        return false;
    }
    const float span = std::max(1e-4f, terrain.MaxHeight - terrain.MinHeight);
    std::vector<std::uint16_t> samples(terrain.Heights.size());
    for (std::size_t i = 0u; i < terrain.Heights.size(); ++i) {
        const double norm = std::clamp(static_cast<double>(terrain.Heights[i] - terrain.MinHeight) / span, 0.0, 1.0);
        samples[i] = static_cast<std::uint16_t>(std::llround(norm * 65535.0));
    }

    std::vector<std::uint8_t> pngBytes;
    const auto encStatus = assetIO->EncodePng16(
        assetIO->User, owner, terrain.Width, terrain.Depth, 1u, samples.data(),
        [](void* u, const void* ptr, std::uint64_t sz) -> bool {
            auto* dst = static_cast<std::vector<std::uint8_t>*>(u);
            if (sz > 0ull && ptr) {
                const auto* b = static_cast<const std::uint8_t*>(ptr);
                dst->assign(b, b + sz);
            }
            return true;
        },
        &pngBytes);
    if (encStatus != Kite::SDK::AssetIOStatus::Ok || pngBytes.empty()) return false;

    return assetIO->WriteProjectBinary(
               assetIO->User, owner, projectRelativePath, pngBytes.data(), pngBytes.size()) ==
           Kite::SDK::AssetIOStatus::Ok;
}

bool TerrainHeightmapIO::ImportHeightmapRaw16(const Kite::SDK::AssetIOService* assetIO,
                                              std::uint64_t owner,
                                              const char* virtualPath,
                                              std::uint32_t width,
                                              std::uint32_t depth,
                                              bool bigEndian,
                                              float minHeight,
                                              float maxHeight,
                                              NativeTerrain& ioTerrain) {
    if (width < 2u || depth < 2u || width > 8192u || depth > 8192u ||
        !std::isfinite(minHeight) || !std::isfinite(maxHeight) || maxHeight <= minHeight) {
        return false;
    }
    std::vector<std::uint8_t> raw;
    if (!ReadAllVfsBytes(assetIO, owner, virtualPath, raw)) return false;
    const std::size_t expectedBytes = static_cast<std::size_t>(width) * depth * 2u;
    if (raw.size() < expectedBytes) return false;

    ioTerrain.Width = width;
    ioTerrain.Depth = depth;
    ioTerrain.MinHeight = minHeight;
    ioTerrain.MaxHeight = maxHeight;
    ioTerrain.EnsureRuntimeStorage(true);

    const float span = maxHeight - minHeight;
    const std::size_t count = static_cast<std::size_t>(width) * depth;
    for (std::size_t i = 0u; i < count; ++i) {
        const std::uint8_t b0 = raw[i * 2u + 0u];
        const std::uint8_t b1 = raw[i * 2u + 1u];
        const std::uint16_t s = bigEndian
            ? static_cast<std::uint16_t>((static_cast<std::uint16_t>(b0) << 8u) | b1)
            : static_cast<std::uint16_t>(static_cast<std::uint16_t>(b0) | (static_cast<std::uint16_t>(b1) << 8u));
        ioTerrain.Heights[i] = minHeight + (static_cast<float>(s) / 65535.0f) * span;
    }
    ioTerrain.MarkAllChunksDirty(0x3u);
    return true;
}

bool TerrainHeightmapIO::ExportHeightmapRaw16(const Kite::SDK::AssetIOService* assetIO,
                                              std::uint64_t owner,
                                              const char* projectRelativePath,
                                              bool bigEndian,
                                              const NativeTerrain& terrain) {
    if (!assetIO || !assetIO->WriteProjectBinary || !projectRelativePath || projectRelativePath[0] == '\0' ||
        !terrain.Valid() || terrain.Heights.size() != static_cast<std::size_t>(terrain.Width) * terrain.Depth) {
        return false;
    }
    const float span = std::max(1e-4f, terrain.MaxHeight - terrain.MinHeight);
    std::vector<std::uint8_t> raw(terrain.Heights.size() * 2u);
    for (std::size_t i = 0u; i < terrain.Heights.size(); ++i) {
        const double norm = std::clamp(static_cast<double>(terrain.Heights[i] - terrain.MinHeight) / span, 0.0, 1.0);
        const std::uint16_t s = static_cast<std::uint16_t>(std::llround(norm * 65535.0));
        if (bigEndian) {
            raw[i * 2u + 0u] = static_cast<std::uint8_t>((s >> 8u) & 0xFFu);
            raw[i * 2u + 1u] = static_cast<std::uint8_t>(s & 0xFFu);
        } else {
            raw[i * 2u + 0u] = static_cast<std::uint8_t>(s & 0xFFu);
            raw[i * 2u + 1u] = static_cast<std::uint8_t>((s >> 8u) & 0xFFu);
        }
    }
    return assetIO->WriteProjectBinary(assetIO->User, owner, projectRelativePath, raw.data(), raw.size()) ==
           Kite::SDK::AssetIOStatus::Ok;
}

bool TerrainHeightmapIO::ImportSplatmapRGBA8(const Kite::SDK::AssetIOService* assetIO,
                                             std::uint64_t owner,
                                             const char* virtualPath,
                                             std::uint32_t width,
                                             std::uint32_t height,
                                             bool isSecondBank,
                                             NativeTerrain& ioTerrain) {
    if (!ioTerrain.Valid() || width < 2u || height < 2u) return false;
    std::vector<std::uint8_t> raw;
    if (!ReadAllVfsBytes(assetIO, owner, virtualPath, raw)) return false;
    const std::size_t expected = static_cast<std::size_t>(width) * height * 4u;
    if (raw.size() < expected) return false;

    ioTerrain.EnsureRuntimeStorage(false);
    const std::uint32_t cxCount = ioTerrain.ChunksX();
    const std::uint32_t czCount = ioTerrain.ChunksZ();
    const std::uint32_t splatRes = ioTerrain.SplatResolutionPerChunk;
    const float worldW = static_cast<float>(std::max(1u, ioTerrain.Width - 1u));
    const float worldD = static_cast<float>(std::max(1u, ioTerrain.Depth - 1u));
    const float step = static_cast<float>(ioTerrain.ChunkSize - 1u);

    for (std::uint32_t cz = 0u; cz < czCount; ++cz) {
        for (std::uint32_t cx = 0u; cx < cxCount; ++cx) {
            auto& dstVec = isSecondBank
                ? ioTerrain.Chunks[cz * cxCount + cx].Splat1RGBA
                : ioTerrain.Chunks[cz * cxCount + cx].Splat0RGBA;
            const float chunkMinX = static_cast<float>(cx) * step;
            const float chunkMaxX = std::min(worldW, chunkMinX + step);
            const float chunkMinZ = static_cast<float>(cz) * step;
            const float chunkMaxZ = std::min(worldD, chunkMinZ + step);

            for (std::uint32_t sz = 0u; sz < splatRes; ++sz) {
                const float v = (splatRes > 1u) ? (static_cast<float>(sz) / static_cast<float>(splatRes - 1u)) : 0.0f;
                const float gz = chunkMinZ + (chunkMaxZ - chunkMinZ) * v;
                const std::uint32_t py = std::min(height - 1u, static_cast<std::uint32_t>(std::llround((gz / worldD) * (height - 1u))));
                for (std::uint32_t sx = 0u; sx < splatRes; ++sx) {
                    const float u = (splatRes > 1u) ? (static_cast<float>(sx) / static_cast<float>(splatRes - 1u)) : 0.0f;
                    const float gx = chunkMinX + (chunkMaxX - chunkMinX) * u;
                    const std::uint32_t px = std::min(width - 1u, static_cast<std::uint32_t>(std::llround((gx / worldW) * (width - 1u))));
                    const std::size_t srcIdx = (static_cast<std::size_t>(py) * width + px) * 4u;
                    const std::size_t dstIdx = (static_cast<std::size_t>(sz) * splatRes + sx) * 4u;
                    for (int c = 0; c < 4; ++c) dstVec[dstIdx + c] = raw[srcIdx + c];
                }
            }
        }
    }
    ioTerrain.MarkAllChunksDirty(0x4u);
    return true;
}

bool TerrainHeightmapIO::ExportSplatmapRGBA8(const Kite::SDK::AssetIOService* assetIO,
                                             std::uint64_t owner,
                                             const char* projectRelativePath,
                                             bool isSecondBank,
                                             const NativeTerrain& terrain,
                                             std::uint32_t& outWidth,
                                             std::uint32_t& outHeight) {
    if (!assetIO || !assetIO->WriteProjectBinary || !projectRelativePath || projectRelativePath[0] == '\0' ||
        !terrain.Valid() || terrain.Chunks.empty()) {
        return false;
    }
    const std::uint32_t cxCount = terrain.ChunksX();
    const std::uint32_t czCount = terrain.ChunksZ();
    const std::uint32_t splatRes = terrain.SplatResolutionPerChunk;
    outWidth = cxCount * splatRes;
    outHeight = czCount * splatRes;
    std::vector<std::uint8_t> raw(static_cast<std::size_t>(outWidth) * outHeight * 4u, 0u);

    for (std::uint32_t cz = 0u; cz < czCount; ++cz) {
        for (std::uint32_t cx = 0u; cx < cxCount; ++cx) {
            const auto& srcVec = isSecondBank
                ? terrain.Chunks[cz * cxCount + cx].Splat1RGBA
                : terrain.Chunks[cz * cxCount + cx].Splat0RGBA;
            if (srcVec.size() != static_cast<std::size_t>(splatRes) * splatRes * 4u) continue;
            for (std::uint32_t sz = 0u; sz < splatRes; ++sz) {
                for (std::uint32_t sx = 0u; sx < splatRes; ++sx) {
                    const std::size_t sIdx = (static_cast<std::size_t>(sz) * splatRes + sx) * 4u;
                    const std::size_t dIdx = (static_cast<std::size_t>(cz * splatRes + sz) * outWidth + (cx * splatRes + sx)) * 4u;
                    for (int c = 0; c < 4; ++c) raw[dIdx + c] = srcVec[sIdx + c];
                }
            }
        }
    }
    return assetIO->WriteProjectBinary(assetIO->User, owner, projectRelativePath, raw.data(), raw.size()) ==
           Kite::SDK::AssetIOStatus::Ok;
}

} // namespace KiteTerrain
