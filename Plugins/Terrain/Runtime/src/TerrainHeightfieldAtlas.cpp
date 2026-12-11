#include <KiteTerrain/TerrainHeightfieldAtlas.hpp>
#include <KiteTerrain/TerrainMaterialAssetSync.hpp>
#include <KiteTerrain/TerrainMeshBuilder.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstring>

namespace KiteTerrain {

namespace {

constexpr std::uint32_t kMinParallelRows = 16u;

bool HasSubmitParallelFor(const Kite::SDK::RuntimeServices* services) noexcept {
    constexpr std::size_t kRequiredSize =
        offsetof(Kite::SDK::RuntimeServices, SubmitParallelFor) + sizeof(services->SubmitParallelFor);
    return services && services->StructSize >= kRequiredSize && services->SubmitParallelFor != nullptr;
}

bool HasStagingRingApi(const Kite::SDK::ProceduralGeometryService* procGeo) noexcept {
    constexpr std::size_t kRequiredSize =
        offsetof(Kite::SDK::ProceduralGeometryService, DiscardTextureStagingSlice) +
        sizeof(procGeo->DiscardTextureStagingSlice);
    return procGeo && procGeo->StructSize >= kRequiredSize &&
           procGeo->AcquireTextureStagingSlice != nullptr &&
           procGeo->CommitTextureStagingSlice != nullptr &&
           procGeo->DiscardTextureStagingSlice != nullptr;
}

bool HasTerrainClipmapApi(const Kite::SDK::ProceduralGeometryService* procGeo) noexcept {
    constexpr std::size_t kRequiredSize =
        offsetof(Kite::SDK::ProceduralGeometryService, DestroyTerrainClipmap) +
        sizeof(procGeo->DestroyTerrainClipmap);
    return procGeo && procGeo->StructSize >= kRequiredSize &&
           procGeo->SetTerrainClipmap != nullptr &&
           procGeo->DestroyTerrainClipmap != nullptr;
}

bool TerrainHasAnyHole(const NativeTerrain& terrain) noexcept {
    for (std::uint8_t h : terrain.HoleQuads) {
        if (h != 0u) return true;
    }
    return false;
}

struct HeightTileRowWorkerCtx {
    std::uint8_t* MappedPtr = nullptr;
    std::uint32_t RowPitchBytes = 0u;
    std::uint32_t TexX = 0u;
    std::uint32_t TexY = 0u;
    std::uint32_t TexW = 0u;
    const NativeTerrain* Terrain = nullptr;
    const TerrainWorldGrid* WorldGrid = nullptr;
    double OriginX = 0.0;
    double OriginZ = 0.0;
    float Spacing = 1.0f;
    float MinH = 0.0f;
    float MaxH = 60.0f;
    bool UseR32Float = false;
    bool FiniteDirect = false;
};

void FillHeightTileRowsWorker(std::uint32_t startRow,
                              std::uint32_t endRow,
                              std::uint32_t /*threadIdx*/,
                              void* userData) noexcept {
    const auto* ctx = static_cast<const HeightTileRowWorkerCtx*>(userData);
    if (!ctx || !ctx->MappedPtr || !ctx->Terrain) return;
    const auto& terrain = *ctx->Terrain;
    const double fallbackOrigin[2]{0.0, 0.0};

    for (std::uint32_t localY = startRow; localY < endRow; ++localY) {
        const std::uint32_t gy = ctx->TexY + localY;
        std::uint8_t* rowPtr = ctx->MappedPtr + static_cast<std::size_t>(localY) * ctx->RowPitchBytes;
        for (std::uint32_t localX = 0u; localX < ctx->TexW; ++localX) {
            const std::uint32_t gx = ctx->TexX + localX;
            float h = 0.0f;
            if (ctx->FiniteDirect && !terrain.Heights.empty()) {
                const std::uint32_t vx = std::min(gx, terrain.Width - 1u);
                const std::uint32_t vz = std::min(gy, terrain.Depth - 1u);
                h = terrain.Heights[static_cast<std::size_t>(vz) * terrain.Width + vx];
            } else if (ctx->WorldGrid) {
                const double wx = ctx->OriginX + static_cast<double>(gx) * static_cast<double>(ctx->Spacing);
                const double wz = ctx->OriginZ + static_cast<double>(gy) * static_cast<double>(ctx->Spacing);
                float unusedN[3]{};
                (void)ctx->WorldGrid->SampleWorldD(
                    wx, wz, terrain.Heights.empty() ? nullptr : &terrain, fallbackOrigin, h, unusedN, nullptr);
            } else if (!terrain.Heights.empty()) {
                const double u = (terrain.Width > 1u && terrain.Spacing > 1e-5f)
                                     ? (static_cast<double>(gx) * static_cast<double>(ctx->Spacing)) /
                                           static_cast<double>(terrain.Spacing)
                                     : 0.0;
                const double v = (terrain.Depth > 1u && terrain.Spacing > 1e-5f)
                                     ? (static_cast<double>(gy) * static_cast<double>(ctx->Spacing)) /
                                           static_cast<double>(terrain.Spacing)
                                     : 0.0;
                const auto vx = static_cast<std::uint32_t>(
                    std::clamp<long long>(std::llround(u), 0ll, static_cast<long long>(terrain.Width - 1u)));
                const auto vz = static_cast<std::uint32_t>(
                    std::clamp<long long>(std::llround(v), 0ll, static_cast<long long>(terrain.Depth - 1u)));
                h = terrain.Heights[static_cast<std::size_t>(vz) * terrain.Width + vx];
            }

            if (ctx->UseR32Float) {
                reinterpret_cast<float*>(rowPtr)[localX] = h;
            } else {
                reinterpret_cast<std::uint16_t*>(rowPtr)[localX] =
                    TerrainHeightfieldAtlas::EncodeHeightR16Unorm(h, ctx->MinH, ctx->MaxH);
            }
        }
    }
}

struct HoleTileRowWorkerCtx {
    std::uint8_t* MappedPtr = nullptr;
    std::uint32_t RowPitchBytes = 0u;
    std::uint32_t TexX = 0u;
    std::uint32_t TexY = 0u;
    std::uint32_t TexW = 0u;
    const NativeTerrain* Terrain = nullptr;
    float Spacing = 1.0f;
    bool FiniteDirect = false;
};

void FillHoleTileRowsWorker(std::uint32_t startRow,
                            std::uint32_t endRow,
                            std::uint32_t /*threadIdx*/,
                            void* userData) noexcept {
    const auto* ctx = static_cast<const HoleTileRowWorkerCtx*>(userData);
    if (!ctx || !ctx->MappedPtr || !ctx->Terrain) return;
    const auto& terrain = *ctx->Terrain;
    const std::uint32_t holeW = (terrain.Width > 1u) ? (terrain.Width - 1u) : 0u;
    const std::uint32_t holeH = (terrain.Depth > 1u) ? (terrain.Depth - 1u) : 0u;

    for (std::uint32_t localY = startRow; localY < endRow; ++localY) {
        const std::uint32_t gy = ctx->TexY + localY;
        std::uint8_t* rowPtr = ctx->MappedPtr + static_cast<std::size_t>(localY) * ctx->RowPitchBytes;
        for (std::uint32_t localX = 0u; localX < ctx->TexW; ++localX) {
            const std::uint32_t gx = ctx->TexX + localX;
            std::uint8_t holeByte = 0u;
            if (holeW > 0u && holeH > 0u && terrain.HoleQuads.size() >= static_cast<std::size_t>(holeW) * holeH) {
                std::uint32_t hx = 0u;
                std::uint32_t hz = 0u;
                if (ctx->FiniteDirect) {
                    hx = std::min(gx, holeW - 1u);
                    hz = std::min(gy, holeH - 1u);
                } else if (terrain.Spacing > 1e-5f) {
                    const double u = (static_cast<double>(gx) * static_cast<double>(ctx->Spacing)) /
                                     static_cast<double>(terrain.Spacing);
                    const double v = (static_cast<double>(gy) * static_cast<double>(ctx->Spacing)) /
                                     static_cast<double>(terrain.Spacing);
                    hx = static_cast<std::uint32_t>(
                        std::clamp<long long>(std::llround(u), 0ll, static_cast<long long>(holeW - 1u)));
                    hz = static_cast<std::uint32_t>(
                        std::clamp<long long>(std::llround(v), 0ll, static_cast<long long>(holeH - 1u)));
                }
                holeByte = (terrain.HoleQuads[static_cast<std::size_t>(hz) * holeW + hx] != 0u) ? 255u : 0u;
            }
            rowPtr[localX] = holeByte;
        }
    }
}

struct SplatTileRowWorkerCtx {
    std::uint8_t* MappedPtr = nullptr;
    std::uint32_t RowPitchBytes = 0u;
    std::uint32_t TexX = 0u;
    std::uint32_t TexY = 0u;
    std::uint32_t TexW = 0u;
    std::uint32_t AtlasW = 1u;
    std::uint32_t AtlasH = 1u;
    const NativeTerrain* Terrain = nullptr;
    const TerrainWorldGrid* WorldGrid = nullptr;
    double OriginX = 0.0;
    double OriginZ = 0.0;
    float Spacing = 1.0f;
    bool HighBand = false; // false -> layers 0..3, true -> layers 4..7
};

void FillSplatTileRowsWorker(std::uint32_t startRow,
                             std::uint32_t endRow,
                             std::uint32_t /*threadIdx*/,
                             void* userData) noexcept {
    const auto* ctx = static_cast<const SplatTileRowWorkerCtx*>(userData);
    if (!ctx || !ctx->MappedPtr || !ctx->Terrain) return;
    const auto& terrain = *ctx->Terrain;
    const double fallbackOrigin[2]{0.0, 0.0};
    const std::uint32_t cxCount = std::max(1u, terrain.ChunksX());
    const std::uint32_t czCount = std::max(1u, terrain.ChunksZ());
    const std::uint32_t chunkSpanVerts = (terrain.ChunkSize > 1u) ? (terrain.ChunkSize - 1u) : 1u;
    const std::uint32_t splatRes = std::max(1u, terrain.SplatResolutionPerChunk);

    for (std::uint32_t localY = startRow; localY < endRow; ++localY) {
        const std::uint32_t gy = ctx->TexY + localY;
        std::uint8_t* rowPtr = ctx->MappedPtr + static_cast<std::size_t>(localY) * ctx->RowPitchBytes;
        for (std::uint32_t localX = 0u; localX < ctx->TexW; ++localX) {
            const std::uint32_t gx = ctx->TexX + localX;
            std::uint8_t weights8[8]{255u, 0u, 0u, 0u, 0u, 0u, 0u, 0u};

            if (ctx->WorldGrid) {
                const double wx = ctx->OriginX + static_cast<double>(gx) * static_cast<double>(ctx->Spacing);
                const double wz = ctx->OriginZ + static_cast<double>(gy) * static_cast<double>(ctx->Spacing);
                float unusedH = 0.0f;
                float unusedN[3]{};
                (void)ctx->WorldGrid->SampleWorldD(
                    wx, wz, terrain.Heights.empty() ? nullptr : &terrain, fallbackOrigin, unusedH, unusedN, weights8);
            } else if (!terrain.Chunks.empty() && terrain.Spacing > 1e-5f) {
                const double normVX = (static_cast<double>(gx) * static_cast<double>(ctx->Spacing)) /
                                      static_cast<double>(terrain.Spacing);
                const double normVZ = (static_cast<double>(gy) * static_cast<double>(ctx->Spacing)) /
                                      static_cast<double>(terrain.Spacing);
                const auto vx = static_cast<std::uint32_t>(
                    std::clamp<long long>(std::llround(normVX), 0ll, static_cast<long long>(std::max(1u, terrain.Width) - 1u)));
                const auto vz = static_cast<std::uint32_t>(
                    std::clamp<long long>(std::llround(normVZ), 0ll, static_cast<long long>(std::max(1u, terrain.Depth) - 1u)));
                const std::uint32_t cx = std::min(vx / chunkSpanVerts, cxCount - 1u);
                const std::uint32_t cz = std::min(vz / chunkSpanVerts, czCount - 1u);
                const auto& ch = terrain.Chunks[static_cast<std::size_t>(cz) * cxCount + cx];
                const double chunkU = static_cast<double>(vx - cx * chunkSpanVerts) / static_cast<double>(chunkSpanVerts);
                const double chunkV = static_cast<double>(vz - cz * chunkSpanVerts) / static_cast<double>(chunkSpanVerts);
                const std::uint32_t sx = std::min(splatRes - 1u, static_cast<std::uint32_t>(std::floor(chunkU * splatRes)));
                const std::uint32_t sz = std::min(splatRes - 1u, static_cast<std::uint32_t>(std::floor(chunkV * splatRes)));
                const std::size_t pxIdx = (static_cast<std::size_t>(sz) * splatRes + sx) * 4u;
                if (pxIdx + 3u < ch.Splat0RGBA.size()) {
                    std::memcpy(&weights8[0], &ch.Splat0RGBA[pxIdx], 4u);
                }
                if (pxIdx + 3u < ch.Splat1RGBA.size()) {
                    std::memcpy(&weights8[4], &ch.Splat1RGBA[pxIdx], 4u);
                }
            }

            std::uint8_t* dst = rowPtr + static_cast<std::size_t>(localX) * 4u;
            const std::uint32_t offset = ctx->HighBand ? 4u : 0u;
            std::memcpy(dst, &weights8[offset], 4u);
        }
    }
}

template <typename CtxT>
void DispatchParallelRows(const Kite::SDK::RuntimeServices* services,
                          std::uint64_t owner,
                          std::uint64_t sceneId,
                          std::uint32_t rows,
                          void (*worker)(std::uint32_t, std::uint32_t, std::uint32_t, void*),
                          CtxT& ctx,
                          TerrainHeightfieldAtlasStats& stats) noexcept {
    if (rows == 0u) return;
    if (rows >= kMinParallelRows && HasSubmitParallelFor(services) &&
        services->SubmitParallelFor(services->User, owner, sceneId, rows, kMinParallelRows, worker, &ctx)) {
        ++stats.ParallelForDispatches;
        return;
    }
    worker(0u, rows, 0u, &ctx);
}

bool UpsertBlankProceduralTex2D(const Kite::SDK::ProceduralGeometryService* procGeo,
                                std::uint64_t owner,
                                std::uint64_t sceneId,
                                std::uint32_t width,
                                std::uint32_t height,
                                Kite::SDK::ProceduralTextureFormat format,
                                std::uint32_t bpp,
                                std::uint64_t& inOutTexId) {
    if (!procGeo || !procGeo->UpsertProceduralTexture || sceneId == 0u || width == 0u || height == 0u) {
        return false;
    }
    const std::size_t byteSize = static_cast<std::size_t>(width) * height * bpp;
    std::vector<std::uint8_t> initZeros(byteSize, 0u);
    Kite::SDK::ProceduralTextureDescPOD desc{};
    desc.StructSize = sizeof(desc);
    desc.Version = Kite::SDK::Version;
    desc.Width = width;
    desc.Height = height;
    desc.ArrayLayers = 1u;
    desc.Format = format;
    desc.IsTextureArray = 0u;
    desc.SRGB = 0u;
    desc.PixelData = initZeros.data();
    desc.ByteSize = byteSize;
    std::uint64_t outId = inOutTexId;
    if (procGeo->UpsertProceduralTexture(procGeo->User, owner, sceneId, inOutTexId, &desc, &outId) !=
            Kite::SDK::ProceduralGeometryStatus::Ok ||
        outId == 0u) {
        return false;
    }
    inOutTexId = outId;
    return true;
}

void DestroyTexIfPresent(const Kite::SDK::ProceduralGeometryService* procGeo,
                         std::uint64_t owner,
                         std::uint64_t sceneId,
                         std::uint64_t& texId) noexcept {
    if (texId != 0u && procGeo && procGeo->DestroyProceduralTexture && sceneId != 0u) {
        (void)procGeo->DestroyProceduralTexture(procGeo->User, owner, sceneId, texId);
    }
    texId = 0u;
}

} // namespace

std::uint16_t TerrainHeightfieldAtlas::EncodeHeightR16Unorm(float localHeight,
                                                            float minHeight,
                                                            float maxHeight) noexcept {
    const float span = std::max(1e-3f, maxHeight - minHeight);
    const float normalized = std::clamp((localHeight - minHeight) / span, 0.0f, 1.0f);
    return static_cast<std::uint16_t>(std::lround(normalized * 65535.0f));
}

float TerrainHeightfieldAtlas::DecodeHeightR16Unorm(std::uint16_t encoded,
                                                    float minHeight,
                                                    float maxHeight) noexcept {
    const float span = std::max(1e-3f, maxHeight - minHeight);
    const float t = static_cast<float>(encoded) / 65535.0f;
    return minHeight + t * span;
}

std::uint64_t TerrainHeightfieldAtlas::ComputeEquivalentCpuMeshBytes(std::uint64_t sampleCount) noexcept {
    // 64 B/vertex (ProceduralVertexPOD) + 2 triangles/sample * 3 indices * 4 B (~24 B/sample),
    // times ~1.31x across 4 skirted CPU LODs.
    constexpr std::uint64_t kLod0BytesPerSample = sizeof(Kite::SDK::ProceduralVertexPOD) + 24ull;
    const std::uint64_t baseBytes = sampleCount * kLod0BytesPerSample;
    return baseBytes + (baseBytes * 31ull) / 100ull;
}

bool TerrainHeightfieldAtlas::EnsureAtlasTextures(const Kite::SDK::ProceduralGeometryService* procGeo,
                                                  const Kite::SDK::AssetIOService* assetIO,
                                                  std::uint64_t owner,
                                                  NativeTerrain& terrain,
                                                  std::uint32_t desiredWidth,
                                                  std::uint32_t desiredHeight,
                                                  bool needHoleMask,
                                                  bool needSplatAtlases) {
    const bool useR32 = (terrain.ClipmapConfig.HeightFormat == TerrainAtlasFormat::R32_FLOAT);
    const auto heightFmt = useR32 ? Kite::SDK::ProceduralTextureFormat::R32_FLOAT
                                  : Kite::SDK::ProceduralTextureFormat::R16_UNORM;
    const std::uint32_t heightBpp = useR32 ? 4u : 2u;

    const bool dimsOrFmtChanged =
        (terrain.HeightfieldAtlasTexId == 0u) ||
        (m_Stats.AtlasWidth != desiredWidth) ||
        (m_Stats.AtlasHeight != desiredHeight) ||
        (m_Stats.BytesPerSample != heightBpp);

    if (dimsOrFmtChanged) {
        DestroyTexIfPresent(procGeo, owner, terrain.SceneId, terrain.HeightfieldAtlasTexId);
        DestroyTexIfPresent(procGeo, owner, terrain.SceneId, terrain.HoleMaskTexId);
        DestroyTexIfPresent(procGeo, owner, terrain.SceneId, terrain.ClipmapSplat0TexId);
        DestroyTexIfPresent(procGeo, owner, terrain.SceneId, terrain.ClipmapSplat1TexId);
        if (!UpsertBlankProceduralTex2D(procGeo, owner, terrain.SceneId, desiredWidth, desiredHeight,
                                        heightFmt, heightBpp, terrain.HeightfieldAtlasTexId)) {
            return false;
        }
        m_Stats.AtlasWidth = desiredWidth;
        m_Stats.AtlasHeight = desiredHeight;
        m_Stats.BytesPerSample = heightBpp;
        ++m_ContentGeneration;
    }

    if (needHoleMask) {
        if (terrain.HoleMaskTexId == 0u) {
            (void)UpsertBlankProceduralTex2D(procGeo, owner, terrain.SceneId, desiredWidth, desiredHeight,
                                            Kite::SDK::ProceduralTextureFormat::R8_UNORM, 1u,
                                            terrain.HoleMaskTexId);
        }
    } else if (terrain.HoleMaskTexId != 0u) {
        DestroyTexIfPresent(procGeo, owner, terrain.SceneId, terrain.HoleMaskTexId);
    }

    if (needSplatAtlases) {
        if (terrain.ClipmapSplat0TexId == 0u) {
            (void)UpsertBlankProceduralTex2D(procGeo, owner, terrain.SceneId, desiredWidth, desiredHeight,
                                            Kite::SDK::ProceduralTextureFormat::RGBA8_UNORM, 4u,
                                            terrain.ClipmapSplat0TexId);
        }
        if (terrain.ClipmapSplat1TexId == 0u) {
            (void)UpsertBlankProceduralTex2D(procGeo, owner, terrain.SceneId, desiredWidth, desiredHeight,
                                            Kite::SDK::ProceduralTextureFormat::RGBA8_UNORM, 4u,
                                            terrain.ClipmapSplat1TexId);
        }
    } else {
        DestroyTexIfPresent(procGeo, owner, terrain.SceneId, terrain.ClipmapSplat0TexId);
        DestroyTexIfPresent(procGeo, owner, terrain.SceneId, terrain.ClipmapSplat1TexId);
    }

    TerrainMeshBuilder::EnsureMaterialArrays(procGeo, owner, terrain, assetIO);
    return terrain.HeightfieldAtlasTexId != 0u;
}

bool TerrainHeightfieldAtlas::UploadTileViaStaging(const Kite::SDK::RuntimeServices* services,
                                                   const Kite::SDK::ProceduralGeometryService* procGeo,
                                                   std::uint64_t owner,
                                                   NativeTerrain& terrain,
                                                   const TerrainWorldGrid* worldGrid,
                                                   const double worldOriginBaseD[2],
                                                   std::uint32_t texX,
                                                   std::uint32_t texY,
                                                   std::uint32_t texW,
                                                   std::uint32_t texH,
                                                   bool useR32Float,
                                                   bool finiteDirect,
                                                   bool uploadHoles,
                                                   bool uploadSplats) {
    if (!procGeo || terrain.SceneId == 0u || terrain.HeightfieldAtlasTexId == 0u || texW == 0u || texH == 0u) {
        return false;
    }

    auto acquireAndFill = [&](std::uint64_t texId, std::uint32_t bpp, auto&& fillViaSlice, auto&& fillFallback) -> bool {
        if (texId == 0u) return false;
        if (HasStagingRingApi(procGeo)) {
            Kite::SDK::TextureStagingSlicePOD slice{};
            slice.StructSize = sizeof(slice);
            slice.Version = Kite::SDK::Version;
            if (procGeo->AcquireTextureStagingSlice(procGeo->User, owner, terrain.SceneId, texId,
                                                    0u, texX, texY, texW, texH, &slice) !=
                    Kite::SDK::ProceduralGeometryStatus::Ok ||
                !slice.MappedPtr || slice.SliceHandle == 0u) {
                return false;
            }
            ++m_Stats.StagingSlicesAcquired;
            const std::uint32_t pitch = std::max(slice.RowPitchBytes, texW * bpp);
            const bool filled = fillViaSlice(static_cast<std::uint8_t*>(slice.MappedPtr), pitch);
            if (!filled) {
                (void)procGeo->DiscardTextureStagingSlice(procGeo->User, owner, terrain.SceneId, slice.SliceHandle);
                ++m_Stats.StagingSlicesDiscarded;
                return false;
            }
            if (procGeo->CommitTextureStagingSlice(procGeo->User, owner, terrain.SceneId, slice.SliceHandle) !=
                Kite::SDK::ProceduralGeometryStatus::Ok) {
                (void)procGeo->DiscardTextureStagingSlice(procGeo->User, owner, terrain.SceneId, slice.SliceHandle);
                ++m_Stats.StagingSlicesDiscarded;
                return false;
            }
            ++m_Stats.StagingSlicesCommitted;
            m_Stats.LastTickBytesUploaded += static_cast<std::uint64_t>(texW) * texH * bpp;
            return true;
        }
        return fillFallback();
    };

    const std::uint32_t hBpp = useR32Float ? 4u : 2u;
    const bool heightOk = acquireAndFill(
        terrain.HeightfieldAtlasTexId, hBpp,
        [&](std::uint8_t* ptr, std::uint32_t pitch) -> bool {
            HeightTileRowWorkerCtx ctx{};
            ctx.MappedPtr = ptr;
            ctx.RowPitchBytes = pitch;
            ctx.TexX = texX;
            ctx.TexY = texY;
            ctx.TexW = texW;
            ctx.Terrain = &terrain;
            ctx.WorldGrid = worldGrid;
            ctx.OriginX = worldOriginBaseD[0];
            ctx.OriginZ = worldOriginBaseD[1];
            ctx.Spacing = m_ConfiguredSpacing;
            ctx.MinH = m_ConfiguredMinH;
            ctx.MaxH = m_ConfiguredMaxH;
            ctx.UseR32Float = useR32Float;
            ctx.FiniteDirect = finiteDirect;
            DispatchParallelRows(services, owner, terrain.SceneId, texH, &FillHeightTileRowsWorker, ctx, m_Stats);
            return true;
        },
        [&]() -> bool {
            if (!procGeo->UpdateTextureRegion) return false;
            std::vector<std::uint8_t> tmp(static_cast<std::size_t>(texW) * texH * hBpp, 0u);
            HeightTileRowWorkerCtx ctx{};
            ctx.MappedPtr = tmp.data();
            ctx.RowPitchBytes = texW * hBpp;
            ctx.TexX = texX;
            ctx.TexY = texY;
            ctx.TexW = texW;
            ctx.Terrain = &terrain;
            ctx.WorldGrid = worldGrid;
            ctx.OriginX = worldOriginBaseD[0];
            ctx.OriginZ = worldOriginBaseD[1];
            ctx.Spacing = m_ConfiguredSpacing;
            ctx.MinH = m_ConfiguredMinH;
            ctx.MaxH = m_ConfiguredMaxH;
            ctx.UseR32Float = useR32Float;
            ctx.FiniteDirect = finiteDirect;
            DispatchParallelRows(services, owner, terrain.SceneId, texH, &FillHeightTileRowsWorker, ctx, m_Stats);
            const bool ok = procGeo->UpdateTextureRegion(
                                procGeo->User, owner, terrain.SceneId, terrain.HeightfieldAtlasTexId,
                                0u, texX, texY, texW, texH, tmp.data(), tmp.size()) ==
                            Kite::SDK::ProceduralGeometryStatus::Ok;
            if (ok) m_Stats.LastTickBytesUploaded += tmp.size();
            return ok;
        });

    if (!heightOk) return false;

    if (uploadHoles && terrain.HoleMaskTexId != 0u) {
        auto runHoleRows = [&](std::uint8_t* ptr, std::uint32_t pitch) {
            HoleTileRowWorkerCtx ctx{};
            ctx.MappedPtr = ptr;
            ctx.RowPitchBytes = pitch;
            ctx.TexX = texX;
            ctx.TexY = texY;
            ctx.TexW = texW;
            ctx.Terrain = &terrain;
            ctx.Spacing = m_ConfiguredSpacing;
            ctx.FiniteDirect = finiteDirect;
            DispatchParallelRows(services, owner, terrain.SceneId, texH, &FillHoleTileRowsWorker, ctx, m_Stats);
        };
        (void)acquireAndFill(
            terrain.HoleMaskTexId, 1u,
            [&](std::uint8_t* ptr, std::uint32_t pitch) -> bool {
                runHoleRows(ptr, pitch);
                return true;
            },
            [&]() -> bool {
                if (!procGeo->UpdateTextureRegion) return false;
                std::vector<std::uint8_t> tmp(static_cast<std::size_t>(texW) * texH, 0u);
                runHoleRows(tmp.data(), texW);
                const bool ok = procGeo->UpdateTextureRegion(
                                    procGeo->User, owner, terrain.SceneId, terrain.HoleMaskTexId,
                                    0u, texX, texY, texW, texH, tmp.data(), tmp.size()) ==
                                Kite::SDK::ProceduralGeometryStatus::Ok;
                if (ok) m_Stats.LastTickBytesUploaded += tmp.size();
                return ok;
            });
    }

    if (uploadSplats && terrain.ClipmapSplat0TexId != 0u && terrain.ClipmapSplat1TexId != 0u) {
        for (int band = 0; band < 2; ++band) {
            const std::uint64_t splatTexId = (band == 0) ? terrain.ClipmapSplat0TexId : terrain.ClipmapSplat1TexId;
            auto runSplatRows = [&](std::uint8_t* ptr, std::uint32_t pitch) {
                SplatTileRowWorkerCtx ctx{};
                ctx.MappedPtr = ptr;
                ctx.RowPitchBytes = pitch;
                ctx.TexX = texX;
                ctx.TexY = texY;
                ctx.TexW = texW;
                ctx.AtlasW = m_Stats.AtlasWidth;
                ctx.AtlasH = m_Stats.AtlasHeight;
                ctx.Terrain = &terrain;
                ctx.WorldGrid = worldGrid;
                ctx.OriginX = worldOriginBaseD[0];
                ctx.OriginZ = worldOriginBaseD[1];
                ctx.Spacing = m_ConfiguredSpacing;
                ctx.HighBand = (band == 1);
                DispatchParallelRows(services, owner, terrain.SceneId, texH, &FillSplatTileRowsWorker, ctx, m_Stats);
            };
            (void)acquireAndFill(
                splatTexId, 4u,
                [&](std::uint8_t* ptr, std::uint32_t pitch) -> bool {
                    runSplatRows(ptr, pitch);
                    return true;
                },
                [&]() -> bool {
                    if (!procGeo->UpdateTextureRegion) return false;
                    std::vector<std::uint8_t> tmp(static_cast<std::size_t>(texW) * texH * 4u, 0u);
                    runSplatRows(tmp.data(), texW * 4u);
                    const bool ok = procGeo->UpdateTextureRegion(
                                        procGeo->User, owner, terrain.SceneId, splatTexId,
                                        0u, texX, texY, texW, texH, tmp.data(), tmp.size()) ==
                                    Kite::SDK::ProceduralGeometryStatus::Ok;
                    if (ok) m_Stats.LastTickBytesUploaded += tmp.size();
                    return ok;
                });
        }
    }

    return true;
}

bool TerrainHeightfieldAtlas::Sync(const Kite::SDK::RuntimeServices* services,
                                   const Kite::SDK::ProceduralGeometryService* procGeo,
                                   const Kite::SDK::AssetIOService* assetIO,
                                   std::uint64_t owner,
                                   NativeTerrain& terrain,
                                   const TerrainWorldGrid* worldGrid,
                                   const Kite::SDK::Transform& terrainXf,
                                   const double observerWorldD[3],
                                   bool forceAll) {
    if (!procGeo || terrain.SceneId == 0u || terrain.EntityId == 0u || !terrain.Valid()) {
        return false;
    }
    if (assetIO) {
        (void)SyncLinkedMaterialAssets(assetIO, owner, terrain, false);
    }

    const bool useWorldGrid = (worldGrid != nullptr);
    const std::uint32_t tileSize = std::clamp(terrain.ClipmapConfig.AtlasTileSize, 32u, 512u);
    const std::uint32_t maxTilesPerSide = std::clamp(terrain.ClipmapConfig.AtlasTilesPerSide, 1u, 16u);
    const std::uint32_t maxAtlasDim = tileSize * maxTilesPerSide;

    std::uint32_t desiredW = 0u;
    std::uint32_t desiredH = 0u;
    float sampleSpacing = std::max(0.0625f, terrain.Spacing);
    bool finiteDirect = false;

    if (!useWorldGrid && !terrain.EnableStreaming &&
        terrain.Width <= maxAtlasDim && terrain.Depth <= maxAtlasDim && !terrain.Heights.empty()) {
        desiredW = terrain.Width;
        desiredH = terrain.Depth;
        sampleSpacing = std::max(0.0625f, terrain.Spacing);
        finiteDirect = true;
    } else {
        desiredW = maxAtlasDim;
        desiredH = maxAtlasDim;
        const double desiredSpan = useWorldGrid
                                       ? std::max(64.0, static_cast<double>(terrain.ClipmapConfig.ClipmapRadiusMeters) * 2.0)
                                       : std::max(64.0, static_cast<double>(std::max(terrain.Width, terrain.Depth) - 1u) *
                                                            static_cast<double>(std::max(0.0625f, terrain.Spacing)));
        sampleSpacing = static_cast<float>(std::max<double>(
            std::max(0.0625f, terrain.Spacing),
            desiredSpan / static_cast<double>(std::max(1u, desiredW - 1u))));
    }

    const std::uint32_t tilesX = std::max(1u, (desiredW + tileSize - 1u) / tileSize);
    const std::uint32_t tilesZ = std::max(1u, (desiredH + tileSize - 1u) / tileSize);
    const bool needHoleMask = TerrainHasAnyHole(terrain);
    if (!useWorldGrid && !terrain.EnableStreaming && terrain.Chunks.empty() && terrain.Layers.size() > 1u) {
        terrain.EnsureRuntimeStorage(false);
    }
    const bool needSplatAtlases = useWorldGrid || !terrain.Chunks.empty();
    const bool useR32 = (terrain.ClipmapConfig.HeightFormat == TerrainAtlasFormat::R32_FLOAT);

    if (!EnsureAtlasTextures(procGeo, assetIO, owner, terrain, desiredW, desiredH, needHoleMask, needSplatAtlases)) {
        return false;
    }

    const double tileWorldSpan = static_cast<double>(tileSize) * static_cast<double>(sampleSpacing);
    std::int32_t startTileX = 0;
    std::int32_t startTileZ = 0;
    double originBaseD[2]{
        static_cast<double>(terrainXf.Position[0]),
        static_cast<double>(terrainXf.Position[2])
    };
    if (useWorldGrid) {
        const double obsX = observerWorldD ? observerWorldD[0] : 0.0;
        const double obsZ = observerWorldD ? observerWorldD[2] : 0.0;
        const auto centerTileX = static_cast<std::int32_t>(std::floor(obsX / tileWorldSpan));
        const auto centerTileZ = static_cast<std::int32_t>(std::floor(obsZ / tileWorldSpan));
        startTileX = centerTileX - static_cast<std::int32_t>(tilesX / 2u);
        startTileZ = centerTileZ - static_cast<std::int32_t>(tilesZ / 2u);
        originBaseD[0] = static_cast<double>(startTileX) * tileWorldSpan;
        originBaseD[1] = static_cast<double>(startTileZ) * tileWorldSpan;
    }

    if (m_Tiles.size() != static_cast<std::size_t>(tilesX) * tilesZ ||
        m_Stats.TileSize != tileSize ||
        m_Stats.TilesX != tilesX ||
        m_Stats.TilesZ != tilesZ ||
        std::abs(m_ConfiguredSpacing - sampleSpacing) > 1e-5f ||
        std::abs(m_ConfiguredMinH - terrain.MinHeight) > 1e-4f ||
        std::abs(m_ConfiguredMaxH - terrain.MaxHeight) > 1e-4f ||
        m_ConfiguredUseWorldGrid != useWorldGrid) {
        m_Tiles.assign(static_cast<std::size_t>(tilesX) * tilesZ, TileState{});
        ++m_ContentGeneration;
    }

    m_ConfiguredOriginD[0] = originBaseD[0];
    m_ConfiguredOriginD[1] = originBaseD[1];
    m_ConfiguredMinH = terrain.MinHeight;
    m_ConfiguredMaxH = terrain.MaxHeight;
    m_ConfiguredSpacing = sampleSpacing;
    m_ConfiguredUseWorldGrid = useWorldGrid;

    m_Stats.TileSize = tileSize;
    m_Stats.TilesX = tilesX;
    m_Stats.TilesZ = tilesZ;
    m_Stats.AtlasTextureBytes = static_cast<std::uint64_t>(desiredW) * desiredH * m_Stats.BytesPerSample;
    m_Stats.HoleMaskBytes = needHoleMask ? static_cast<std::uint64_t>(desiredW) * desiredH : 0ull;
    m_Stats.SplatAtlasBytes = needSplatAtlases ? (2ull * static_cast<std::uint64_t>(desiredW) * desiredH * 4ull) : 0ull;
    const std::uint64_t gridSamples =
        useWorldGrid
            ? static_cast<std::uint64_t>(std::llround((static_cast<double>(desiredW - 1u) * sampleSpacing) /
                                                      std::max(0.0625f, terrain.Spacing) + 1.0)) *
                  static_cast<std::uint64_t>(std::llround((static_cast<double>(desiredH - 1u) * sampleSpacing) /
                                                          std::max(0.0625f, terrain.Spacing) + 1.0))
            : static_cast<std::uint64_t>(terrain.Width) * terrain.Depth;
    m_Stats.EquivalentCpuMeshBytes = ComputeEquivalentCpuMeshBytes(gridSamples);
    m_Stats.WorldSpanX = static_cast<double>(desiredW - 1u) * static_cast<double>(sampleSpacing);
    m_Stats.WorldSpanZ = static_cast<double>(desiredH - 1u) * static_cast<double>(sampleSpacing);
    m_Stats.OriginX = originBaseD[0];
    m_Stats.OriginZ = originBaseD[1];
    m_Stats.SampleSpacingMeters = sampleSpacing;
    m_Stats.LastTickTileUploads = 0u;
    m_Stats.LastTickBytesUploaded = 0ull;

    if (forceAll || terrain.HeightfieldAtlasDirty || terrain.SplatsDirty || terrain.MaterialArraysDirty || !m_ClipmapSyncedOnce) {
        MarkAllDirty();
    }

    bool anyUploaded = false;
    for (std::uint32_t tz = 0u; tz < tilesZ; ++tz) {
        for (std::uint32_t tx = 0u; tx < tilesX; ++tx) {
            auto& tile = m_Tiles[static_cast<std::size_t>(tz) * tilesX + tx];
            const std::int32_t targetWX = useWorldGrid ? (startTileX + static_cast<std::int32_t>(tx)) : static_cast<std::int32_t>(tx);
            const std::int32_t targetWZ = useWorldGrid ? (startTileZ + static_cast<std::int32_t>(tz)) : static_cast<std::int32_t>(tz);
            const bool tileDirty =
                tile.Dirty ||
                tile.WorldTileX != targetWX ||
                tile.WorldTileZ != targetWZ ||
                tile.UploadedGeneration != m_ContentGeneration;
            if (!tileDirty) continue;

            const std::uint32_t texX = tx * tileSize;
            const std::uint32_t texY = tz * tileSize;
            const std::uint32_t texW = std::min(tileSize, desiredW - texX);
            const std::uint32_t texH = std::min(tileSize, desiredH - texY);
            if (!UploadTileViaStaging(services, procGeo, owner, terrain, worldGrid, originBaseD,
                                      texX, texY, texW, texH, useR32, finiteDirect, needHoleMask, needSplatAtlases)) {
                return false;
            }
            tile.WorldTileX = targetWX;
            tile.WorldTileZ = targetWZ;
            tile.UploadedGeneration = m_ContentGeneration;
            tile.Dirty = false;
            ++m_Stats.TileUploadsTotal;
            ++m_Stats.LastTickTileUploads;
            anyUploaded = true;
        }
    }

    if (!anyUploaded) {
        ++m_Stats.CleanFramesZeroUpload;
    }

    if ((anyUploaded || !m_ClipmapSyncedOnce) && HasTerrainClipmapApi(procGeo)) {
        Kite::SDK::TerrainClipmapDescPOD clip{};
        clip.StructSize = sizeof(clip);
        clip.Version = Kite::SDK::Version;
        clip.EntityHandle = terrain.EntityId;
        clip.ContentRevision = m_ContentGeneration + m_Stats.TileUploadsTotal;
        clip.Flags = Kite::SDK::TerrainClipmapFlagVisible |
                     Kite::SDK::TerrainClipmapFlagCastsShadows |
                     Kite::SDK::TerrainClipmapFlagEnableAsyncDeform;
        if (terrain.ClipmapConfig.RTProxyRadiusMeters > 0.0f) {
            clip.Flags |= Kite::SDK::TerrainClipmapFlagEnableRTProxy;
        }
        clip.ClipmapRings = std::clamp(terrain.ClipmapConfig.ClipmapRings, 1u, 16u);
        clip.HeightmapAtlasTexId = terrain.HeightfieldAtlasTexId;
        clip.Splat0AtlasTexId = terrain.ClipmapSplat0TexId;
        clip.Splat1AtlasTexId = terrain.ClipmapSplat1TexId;
        clip.HoleMaskTexId = terrain.HoleMaskTexId;
        clip.AlbedoArrayTexId = terrain.AlbedoArrayTexId;
        clip.NormalArrayTexId = terrain.NormalArrayTexId;
        clip.ORMArrayTexId = terrain.ORMArrayTexId;
        clip.WorldOriginD[0] = originBaseD[0];
        clip.WorldOriginD[1] = static_cast<double>(terrainXf.Position[1]) + static_cast<double>(terrain.Elevation);
        clip.WorldOriginD[2] = originBaseD[1];
        clip.BoundsMin[0] = 0.0f;
        clip.BoundsMin[1] = terrain.MinHeight;
        clip.BoundsMin[2] = 0.0f;
        clip.BoundsMax[0] = static_cast<float>(m_Stats.WorldSpanX);
        clip.BoundsMax[1] = terrain.MaxHeight;
        clip.BoundsMax[2] = static_cast<float>(m_Stats.WorldSpanZ);
        clip.SpacingMeters = sampleSpacing;
        clip.BaseCellMeters = std::max(0.0625f, terrain.ClipmapConfig.BaseCellMeters);
        clip.ClipmapRadiusMeters = std::max(64.0f, terrain.ClipmapConfig.ClipmapRadiusMeters);
        clip.ElevationMeters = terrain.Elevation;
        clip.MinHeightMeters = terrain.MinHeight;
        clip.MaxHeightMeters = terrain.MaxHeight;
        clip.TileVertsPerSide = tileSize;
        clip.AtlasGridTilesX = tilesX;
        clip.AtlasGridTilesZ = tilesZ;
        clip.AtlasTexWidth = desiredW;
        clip.AtlasTexHeight = desiredH;
        clip.DeformGridMeters = std::max(16.0f, terrain.ClipmapConfig.DeformGridMeters);
        clip.DeformResolution = std::clamp(terrain.ClipmapConfig.DeformResolution, 128u, 2048u);
        clip.CollisionDeformThreshold = terrain.ClipmapConfig.CollisionDeformThreshold;
        clip.RTProxyRadiusMeters = terrain.ClipmapConfig.RTProxyRadiusMeters;
        clip.LayerCount = static_cast<std::uint32_t>(terrain.Layers.size());
        clip.MaterialPath = terrain.MaterialPath.empty() ? nullptr : terrain.MaterialPath.c_str();
        float maxPomH = 0.0f;
        for (std::size_t li = 0u; li < 8u; ++li) {
            if (li < terrain.Layers.size()) {
                const auto& l = terrain.Layers[li];
                clip.LayerTiling[li] = (l.TilingScale > 1e-4f) ? l.TilingScale : 0.25f;
                if (l.HeightScale > maxPomH) maxPomH = l.HeightScale;
            } else {
                clip.LayerTiling[li] = 0.25f;
            }
        }
        clip.POMHeightScale = (maxPomH > 1e-4f) ? std::clamp(maxPomH, 0.0f, 0.25f) : 0.05f;

        std::uint64_t outClipmapId = terrain.TerrainClipmapId;
        if (procGeo->SetTerrainClipmap(procGeo->User, owner, terrain.SceneId,
                                       terrain.TerrainClipmapId, &clip, &outClipmapId) ==
                Kite::SDK::ProceduralGeometryStatus::Ok &&
            outClipmapId != 0u) {
            terrain.TerrainClipmapId = outClipmapId;
            m_ClipmapSyncedOnce = true;
        }
    }

    terrain.HeightfieldAtlasDirty = false;
    terrain.SplatsDirty = false;
    return true;
}

bool TerrainHeightfieldAtlas::MarkLocalGridRectDirty(std::uint32_t minVX, std::uint32_t minVZ,
                                                     std::uint32_t maxVX, std::uint32_t maxVZ) {
    if (m_Tiles.empty() || m_Stats.TileSize == 0u || m_Stats.TilesX == 0u || m_Stats.TilesZ == 0u) {
        return false;
    }
    const std::uint32_t x0 = std::min(minVX / m_Stats.TileSize, m_Stats.TilesX - 1u);
    const std::uint32_t z0 = std::min(minVZ / m_Stats.TileSize, m_Stats.TilesZ - 1u);
    const std::uint32_t x1 = std::min(maxVX / m_Stats.TileSize, m_Stats.TilesX - 1u);
    const std::uint32_t z1 = std::min(maxVZ / m_Stats.TileSize, m_Stats.TilesZ - 1u);
    for (std::uint32_t tz = z0; tz <= z1; ++tz) {
        for (std::uint32_t tx = x0; tx <= x1; ++tx) {
            m_Tiles[static_cast<std::size_t>(tz) * m_Stats.TilesX + tx].Dirty = true;
        }
    }
    ++m_ContentGeneration;
    return true;
}

bool TerrainHeightfieldAtlas::MarkWorldRectDirty(double minWorldX, double minWorldZ,
                                                 double maxWorldX, double maxWorldZ) {
    if (m_Tiles.empty() || m_ConfiguredSpacing <= 1e-5f || m_Stats.AtlasWidth == 0u || m_Stats.AtlasHeight == 0u) {
        return false;
    }
    const double loX = std::min(minWorldX, maxWorldX);
    const double hiX = std::max(minWorldX, maxWorldX);
    const double loZ = std::min(minWorldZ, maxWorldZ);
    const double hiZ = std::max(minWorldZ, maxWorldZ);
    const double invSpacing = 1.0 / static_cast<double>(m_ConfiguredSpacing);

    const std::int64_t g0x = std::max<std::int64_t>(0, static_cast<std::int64_t>(std::floor((loX - m_ConfiguredOriginD[0]) * invSpacing)));
    const std::int64_t g0z = std::max<std::int64_t>(0, static_cast<std::int64_t>(std::floor((loZ - m_ConfiguredOriginD[1]) * invSpacing)));
    const std::int64_t g1x = std::min<std::int64_t>(static_cast<std::int64_t>(m_Stats.AtlasWidth - 1u),
                                                     static_cast<std::int64_t>(std::ceil((hiX - m_ConfiguredOriginD[0]) * invSpacing)));
    const std::int64_t g1z = std::min<std::int64_t>(static_cast<std::int64_t>(m_Stats.AtlasHeight - 1u),
                                                     static_cast<std::int64_t>(std::ceil((hiZ - m_ConfiguredOriginD[1]) * invSpacing)));
    if (g0x > g1x || g0z > g1z) return false;
    return MarkLocalGridRectDirty(static_cast<std::uint32_t>(g0x), static_cast<std::uint32_t>(g0z),
                                  static_cast<std::uint32_t>(g1x), static_cast<std::uint32_t>(g1z));
}

void TerrainHeightfieldAtlas::MarkAllDirty() noexcept {
    for (auto& tile : m_Tiles) {
        tile.Dirty = true;
    }
    ++m_ContentGeneration;
}

void TerrainHeightfieldAtlas::Destroy(const Kite::SDK::ProceduralGeometryService* procGeo,
                                      std::uint64_t owner,
                                      NativeTerrain& terrain) {
    if (procGeo && terrain.SceneId != 0u) {
        if (terrain.TerrainClipmapId != 0u && HasTerrainClipmapApi(procGeo)) {
            (void)procGeo->DestroyTerrainClipmap(procGeo->User, owner, terrain.SceneId, terrain.TerrainClipmapId);
        }
        DestroyTexIfPresent(procGeo, owner, terrain.SceneId, terrain.HeightfieldAtlasTexId);
        DestroyTexIfPresent(procGeo, owner, terrain.SceneId, terrain.HoleMaskTexId);
        DestroyTexIfPresent(procGeo, owner, terrain.SceneId, terrain.ClipmapSplat0TexId);
        DestroyTexIfPresent(procGeo, owner, terrain.SceneId, terrain.ClipmapSplat1TexId);
    }
    terrain.TerrainClipmapId = 0u;
    terrain.HeightfieldAtlasTexId = 0u;
    terrain.HoleMaskTexId = 0u;
    terrain.ClipmapSplat0TexId = 0u;
    terrain.ClipmapSplat1TexId = 0u;
    m_Tiles.clear();
    m_Stats = {};
    m_ClipmapSyncedOnce = false;
}

} // namespace KiteTerrain
