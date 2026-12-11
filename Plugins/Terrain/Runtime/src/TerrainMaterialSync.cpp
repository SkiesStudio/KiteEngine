#include <KiteTerrain/TerrainMeshBuilder.hpp>
#include <KiteTerrain/TerrainMaterialAssetSync.hpp>
#include <KiteTerrain/TerrainProxyMaterialBinding.hpp>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <vector>

namespace KiteTerrain {

namespace {

std::uint8_t FloatToByte(float v) noexcept {
    const float clamped = std::clamp(v, 0.0f, 1.0f);
    return static_cast<std::uint8_t>(std::lround(clamped * 255.0f));
}

struct DecodedLayerRgba8 {
    std::uint32_t Width = 0u;
    std::uint32_t Height = 0u;
    std::vector<std::uint8_t> Pixels;
};

void ResampleRgba8Bilinear(const DecodedLayerRgba8& src,
                           std::uint32_t dstW,
                           std::uint32_t dstH,
                           std::uint8_t* dstOut) noexcept {
    if (src.Width == 0u || src.Height == 0u || src.Pixels.empty() || dstW == 0u || dstH == 0u) return;
    if (src.Width == dstW && src.Height == dstH) {
        std::memcpy(dstOut, src.Pixels.data(), static_cast<std::size_t>(dstW) * dstH * 4u);
        return;
    }
    for (std::uint32_t y = 0u; y < dstH; ++y) {
        const float v = (dstH > 1u) ? (static_cast<float>(y) / static_cast<float>(dstH - 1u)) : 0.0f;
        const float fy = v * static_cast<float>(src.Height > 1u ? src.Height - 1u : 0u);
        const std::uint32_t y0 = std::min(static_cast<std::uint32_t>(fy), src.Height - 1u);
        const std::uint32_t y1 = std::min(y0 + 1u, src.Height - 1u);
        const float ty = fy - static_cast<float>(y0);
        for (std::uint32_t x = 0u; x < dstW; ++x) {
            const float u = (dstW > 1u) ? (static_cast<float>(x) / static_cast<float>(dstW - 1u)) : 0.0f;
            const float fx = u * static_cast<float>(src.Width > 1u ? src.Width - 1u : 0u);
            const std::uint32_t x0 = std::min(static_cast<std::uint32_t>(fx), src.Width - 1u);
            const std::uint32_t x1 = std::min(x0 + 1u, src.Width - 1u);
            const float tx = fx - static_cast<float>(x0);
            const std::size_t i00 = (static_cast<std::size_t>(y0) * src.Width + x0) * 4u;
            const std::size_t i10 = (static_cast<std::size_t>(y0) * src.Width + x1) * 4u;
            const std::size_t i01 = (static_cast<std::size_t>(y1) * src.Width + x0) * 4u;
            const std::size_t i11 = (static_cast<std::size_t>(y1) * src.Width + x1) * 4u;
            const std::size_t outIdx = (static_cast<std::size_t>(y) * dstW + x) * 4u;
            for (int c = 0; c < 4; ++c) {
                const float c00 = static_cast<float>(src.Pixels[i00 + c]);
                const float c10 = static_cast<float>(src.Pixels[i10 + c]);
                const float c01 = static_cast<float>(src.Pixels[i01 + c]);
                const float c11 = static_cast<float>(src.Pixels[i11 + c]);
                const float r0 = c00 + (c10 - c00) * tx;
                const float r1 = c01 + (c11 - c01) * tx;
                dstOut[outIdx + c] = static_cast<std::uint8_t>(std::clamp(std::lround(r0 + (r1 - r0) * ty), 0l, 255l));
            }
        }
    }
}

bool TryDecodeVfsLayerImage(const Kite::SDK::AssetIOService* assetIO,
                            std::uint64_t owner,
                            const std::string& path,
                            DecodedLayerRgba8& outImg) {
    outImg = {};
    if (!assetIO || !assetIO->ReadVfsBinary || !assetIO->DecodeImage16 || owner == 0u || path.empty()) {
        return false;
    }
    std::vector<std::uint8_t> encoded;
    if (assetIO->ReadVfsBinary(
            assetIO->User, owner, path.c_str(),
            [](void* u, const void* ptr, std::uint64_t sz) -> bool {
                auto* dst = static_cast<std::vector<std::uint8_t>*>(u);
                if (sz > 0ull && ptr) {
                    const auto* b = static_cast<const std::uint8_t*>(ptr);
                    dst->assign(b, b + sz);
                }
                return true;
            },
            &encoded) != Kite::SDK::AssetIOStatus::Ok || encoded.empty()) {
        return false;
    }
    const auto st = assetIO->DecodeImage16(
        assetIO->User, owner, encoded.data(), encoded.size(), 4u,
        [](void* u, std::uint32_t w, std::uint32_t h, std::uint32_t ch,
           const std::uint16_t* px, std::uint64_t count) -> bool {
            auto* img = static_cast<DecodedLayerRgba8*>(u);
            if (!px || w == 0u || h == 0u || ch < 4u || count < static_cast<std::uint64_t>(w) * h * ch) {
                return false;
            }
            img->Width = w;
            img->Height = h;
            const std::size_t totalPx = static_cast<std::size_t>(w) * h;
            img->Pixels.resize(totalPx * 4u);
            for (std::size_t p = 0u; p < totalPx; ++p) {
                img->Pixels[p * 4u + 0u] = static_cast<std::uint8_t>(px[p * ch + 0u] >> 8u);
                img->Pixels[p * 4u + 1u] = static_cast<std::uint8_t>(px[p * ch + 1u] >> 8u);
                img->Pixels[p * 4u + 2u] = static_cast<std::uint8_t>(px[p * ch + 2u] >> 8u);
                img->Pixels[p * 4u + 3u] = static_cast<std::uint8_t>(px[p * ch + 3u] >> 8u);
            }
            return true;
        },
        &outImg);
    return st == Kite::SDK::AssetIOStatus::Ok && outImg.Width > 0u && outImg.Height > 0u && !outImg.Pixels.empty();
}

bool TryCreateOrFallbackMaterialArray(const Kite::SDK::ProceduralGeometryService* procGeo,
                                      const Kite::SDK::AssetIOService* assetIO,
                                      std::uint64_t owner,
                                      std::uint64_t sceneId,
                                      std::uint64_t& inOutTextureId,
                                      const std::vector<std::string>& paths,
                                      bool srgb,
                                      const std::vector<std::array<std::uint8_t, 4>>& fallbackPixels) {
    if (!procGeo || sceneId == 0u || paths.empty() || fallbackPixels.size() != paths.size()) {
        return false;
    }
    bool allPathsValid = procGeo->CreateTextureArrayFromAssets != nullptr;
    std::vector<const char*> cpaths;
    if (allPathsValid) {
        cpaths.reserve(paths.size());
        for (const auto& p : paths) {
            if (p.empty()) {
                allPathsValid = false;
                break;
            }
            cpaths.push_back(p.c_str());
        }
    }
    if (allPathsValid) {
        const auto st = procGeo->CreateTextureArrayFromAssets(
            procGeo->User, owner, sceneId, inOutTextureId,
            cpaths.data(), static_cast<std::uint32_t>(cpaths.size()), srgb, &inOutTextureId);
        if (st == Kite::SDK::ProceduralGeometryStatus::Ok && inOutTextureId != 0u) {
            return true;
        }
    }
    if (!procGeo->UpsertProceduralTexture) {
        return false;
    }

    // Independent per-layer fallback: keep valid decoded textures even when sibling layers lack paths.
    std::vector<DecodedLayerRgba8> decoded(paths.size());
    std::uint32_t targetW = 0u;
    std::uint32_t targetH = 0u;
    bool anyDecoded = false;
    for (std::size_t i = 0u; i < paths.size(); ++i) {
        if (!paths[i].empty() && TryDecodeVfsLayerImage(assetIO, owner, paths[i], decoded[i])) {
            if (!anyDecoded) {
                targetW = std::clamp(decoded[i].Width, 1u, 1024u);
                targetH = std::clamp(decoded[i].Height, 1u, 1024u);
                anyDecoded = true;
            }
        }
    }

    const std::uint32_t texW = anyDecoded ? targetW : 1u;
    const std::uint32_t texH = anyDecoded ? targetH : 1u;
    const std::size_t sliceBytes = static_cast<std::size_t>(texW) * texH * 4u;
    std::vector<std::uint8_t> packed(sliceBytes * paths.size(), 0u);

    for (std::size_t i = 0u; i < paths.size(); ++i) {
        std::uint8_t* sliceDst = packed.data() + i * sliceBytes;
        if (anyDecoded && !decoded[i].Pixels.empty()) {
            ResampleRgba8Bilinear(decoded[i], texW, texH, sliceDst);
        } else {
            const auto& px = fallbackPixels[i];
            for (std::size_t off = 0u; off < sliceBytes; off += 4u) {
                sliceDst[off + 0u] = px[0];
                sliceDst[off + 1u] = px[1];
                sliceDst[off + 2u] = px[2];
                sliceDst[off + 3u] = px[3];
            }
        }
    }

    Kite::SDK::ProceduralTextureDescPOD desc{};
    desc.StructSize = sizeof(desc);
    desc.Version = Kite::SDK::Version;
    desc.Width = texW;
    desc.Height = texH;
    desc.ArrayLayers = static_cast<std::uint32_t>(paths.size());
    desc.Format = Kite::SDK::ProceduralTextureFormat::RGBA8_UNORM;
    desc.IsTextureArray = 1u;
    desc.SRGB = srgb ? 1u : 0u;
    desc.PixelData = packed.data();
    desc.ByteSize = packed.size();
    return procGeo->UpsertProceduralTexture(
               procGeo->User, owner, sceneId, inOutTextureId, &desc, &inOutTextureId) ==
           Kite::SDK::ProceduralGeometryStatus::Ok;
}

bool AllocateBlankSplatPoolTexture(const Kite::SDK::ProceduralGeometryService* procGeo,
                                   std::uint64_t owner,
                                   std::uint64_t sceneId,
                                   std::uint64_t& inOutTextureId,
                                   std::uint32_t res,
                                   std::uint32_t capacity,
                                   bool secondBank) {
    if (!procGeo || !procGeo->UpsertProceduralTexture || sceneId == 0u || res == 0u || capacity == 0u) {
        return false;
    }
    const std::size_t sliceBytes = static_cast<std::size_t>(res) * res * 4u;
    std::vector<std::uint8_t> packed(sliceBytes * capacity, 0u);
    if (!secondBank) {
        for (std::uint32_t i = 0u; i < capacity; ++i) {
            std::uint8_t* dst = packed.data() + static_cast<std::size_t>(i) * sliceBytes;
            for (std::size_t p = 0u; p < sliceBytes; p += 4u) {
                dst[p] = 255u;
            }
        }
    }
    Kite::SDK::ProceduralTextureDescPOD desc{};
    desc.StructSize = sizeof(desc);
    desc.Version = Kite::SDK::Version;
    desc.Width = res;
    desc.Height = res;
    desc.ArrayLayers = capacity;
    desc.Format = Kite::SDK::ProceduralTextureFormat::RGBA8_UNORM;
    desc.IsTextureArray = 1u;
    desc.SRGB = 0u;
    desc.PixelData = packed.data();
    desc.ByteSize = packed.size();
    return procGeo->UpsertProceduralTexture(
               procGeo->User, owner, sceneId, inOutTextureId, &desc, &inOutTextureId) ==
           Kite::SDK::ProceduralGeometryStatus::Ok;
}

void UploadSliceBytes(const Kite::SDK::ProceduralGeometryService* procGeo,
                      std::uint64_t owner,
                      std::uint64_t sceneId,
                      std::uint64_t texId,
                      std::uint32_t sliceIdx,
                      std::uint32_t res,
                      const std::uint8_t* rgbaBytes,
                      std::size_t byteSize) {
    if (!procGeo || !procGeo->UpdateTextureRegion || texId == 0u || !rgbaBytes) return;
    (void)procGeo->UpdateTextureRegion(
        procGeo->User, owner, sceneId, texId, sliceIdx, 0u, 0u, res, res, rgbaBytes, byteSize);
}

void SyncSplatTextureArrays(const Kite::SDK::ProceduralGeometryService* procGeo,
                            std::uint64_t owner,
                            NativeTerrain& terrain,
                            bool forceAllChunks) {
    if (!procGeo || terrain.SceneId == 0u || terrain.Chunks.empty()) {
        return;
    }
    const std::uint32_t totalChunks = static_cast<std::uint32_t>(terrain.Chunks.size());
    const std::uint32_t desiredCap = std::clamp(totalChunks, 1u, TerrainSplatPool::kMaxSlices);
    if (!TerrainMeshBuilder::EnsureSplatPoolAllocated(procGeo, owner, terrain, desiredCap)) {
        return;
    }
    const std::uint32_t res = terrain.SplatResolutionPerChunk;
    const std::size_t sliceBytes = static_cast<std::size_t>(res) * res * 4u;
    for (std::uint32_t i = 0u; i < totalChunks; ++i) {
        const auto& c = terrain.Chunks[i];
        const bool wasMapped = (terrain.SplatPool.FindSlice(i) != UINT32_MAX);
        if (!forceAllChunks && wasMapped && (c.DirtyFlags & 0x4u) == 0u) {
            continue;
        }
        const std::uint32_t sliceIdx = terrain.SplatPool.AcquireSlice(i);
        if (c.Splat0RGBA.size() == sliceBytes) {
            UploadSliceBytes(procGeo, owner, terrain.SceneId, terrain.Splat0ArrayTexId, sliceIdx, res,
                             c.Splat0RGBA.data(), sliceBytes);
        }
        if (c.Splat1RGBA.size() == sliceBytes) {
            UploadSliceBytes(procGeo, owner, terrain.SceneId, terrain.Splat1ArrayTexId, sliceIdx, res,
                             c.Splat1RGBA.data(), sliceBytes);
        }
    }
    terrain.SplatsDirty = false;

    bool wantsTess2D = (terrain.Splat0Atlas2DTexId != 0u);
    if (!wantsTess2D) {
        for (const auto& layer : terrain.Layers) {
            if ((layer.ReliefMode == 2u || layer.ReliefMode == 3u) && layer.DisplacementMagnitude > 1e-5f) {
                wantsTess2D = true;
                break;
            }
        }
    }
    if (wantsTess2D && procGeo->UpsertProceduralTexture && terrain.ChunksX() > 0u && terrain.ChunksZ() > 0u) {
        const std::uint32_t cxCount = terrain.ChunksX();
        const std::uint32_t czCount = terrain.ChunksZ();
        const std::uint32_t atlasW = cxCount * res;
        const std::uint32_t atlasH = czCount * res;
        std::vector<std::uint8_t> sp0Atlas(static_cast<std::size_t>(atlasW) * atlasH * 4u, 0u);
        std::vector<std::uint8_t> sp1Atlas(static_cast<std::size_t>(atlasW) * atlasH * 4u, 0u);
        for (std::uint32_t cz = 0u; cz < czCount; ++cz) {
            for (std::uint32_t cx = 0u; cx < cxCount; ++cx) {
                const std::uint32_t ci = cz * cxCount + cx;
                if (ci >= terrain.Chunks.size()) continue;
                const auto& ch = terrain.Chunks[ci];
                for (std::uint32_t sy = 0u; sy < res; ++sy) {
                    const std::uint32_t dy = cz * res + sy;
                    const std::uint32_t dx = cx * res;
                    const std::size_t dstOff = (static_cast<std::size_t>(dy) * atlasW + dx) * 4u;
                    const std::size_t srcOff = static_cast<std::size_t>(sy) * res * 4u;
                    if (ch.Splat0RGBA.size() == sliceBytes) {
                        std::memcpy(sp0Atlas.data() + dstOff, ch.Splat0RGBA.data() + srcOff, static_cast<std::size_t>(res) * 4u);
                    } else {
                        for (std::uint32_t sx = 0u; sx < res; ++sx) {
                            sp0Atlas[dstOff + sx * 4u + 0u] = 255u;
                        }
                    }
                    if (ch.Splat1RGBA.size() == sliceBytes) {
                        std::memcpy(sp1Atlas.data() + dstOff, ch.Splat1RGBA.data() + srcOff, static_cast<std::size_t>(res) * 4u);
                    }
                }
            }
        }
        auto upload2DSplatAtlas = [&](std::uint64_t& texId, const std::vector<std::uint8_t>& px) {
            Kite::SDK::ProceduralTextureDescPOD desc{};
            desc.StructSize = sizeof(desc);
            desc.Version = Kite::SDK::Version;
            desc.Width = atlasW;
            desc.Height = atlasH;
            desc.ArrayLayers = 1u;
            desc.Format = Kite::SDK::ProceduralTextureFormat::RGBA8_UNORM;
            desc.IsTextureArray = 0u;
            desc.SRGB = 0u;
            desc.PixelData = px.data();
            desc.ByteSize = px.size();
            (void)procGeo->UpsertProceduralTexture(procGeo->User, owner, terrain.SceneId, texId, &desc, &texId);
        };
        upload2DSplatAtlas(terrain.Splat0Atlas2DTexId, sp0Atlas);
        upload2DSplatAtlas(terrain.Splat1Atlas2DTexId, sp1Atlas);
    }
}


void UploadChunkLodChain(const Kite::SDK::ProceduralGeometryService* procGeo,
                         std::uint64_t owner,
                         std::uint64_t sceneId,
                         std::uint64_t proxyId,
                         const BuiltTerrainChunk& built) {
    if (!procGeo || !procGeo->SetProxyLODChain || proxyId == 0u) return;
    std::array<Kite::SDK::ProceduralMeshLODDescPOD, TerrainMeshBuilder::kLodCount> lodDescs{};
    std::uint32_t validLodCount = 0u;
    for (std::uint32_t l = 0u; l < TerrainMeshBuilder::kLodCount; ++l) {
        const auto& src = built.LODs[l];
        if (src.Vertices.empty() || src.Indices.empty()) continue;
        auto& dst = lodDescs[validLodCount++];
        dst.StructSize = sizeof(dst);
        dst.Version = Kite::SDK::Version;
        dst.Vertices = src.Vertices.data();
        dst.VertexCount = static_cast<std::uint32_t>(src.Vertices.size());
        dst.Indices = src.Indices.data();
        dst.IndexCount = static_cast<std::uint32_t>(src.Indices.size());
        dst.MaxDistance = src.MaxDistance;
    }
    if (validLodCount > 0u) {
        (void)procGeo->SetProxyLODChain(procGeo->User, owner, sceneId, proxyId, lodDescs.data(), validLodCount);
    }
}

} // namespace

void TerrainMeshBuilder::EnsureMaterialArrays(const Kite::SDK::ProceduralGeometryService* procGeo,
                                              std::uint64_t owner,
                                              NativeTerrain& terrain,
                                              const Kite::SDK::AssetIOService* assetIO) {
    if (!procGeo || terrain.SceneId == 0u || terrain.Layers.empty()) return;
    if (assetIO) {
        (void)SyncLinkedMaterialAssets(assetIO, owner, terrain, false);
    }
    if (!terrain.MaterialArraysDirty &&
        terrain.AlbedoArrayTexId != 0u &&
        terrain.NormalArrayTexId != 0u &&
        terrain.ORMArrayTexId != 0u) {
        return;
    }
    const std::size_t layerCount = terrain.Layers.size();
    std::vector<std::string> albPaths(layerCount), nrmPaths(layerCount), ormPaths(layerCount);
    std::vector<std::array<std::uint8_t, 4>> albFallback(layerCount), nrmFallback(layerCount), ormFallback(layerCount);
    bool anySpecialOrmOrHeight = false;
    bool anyTessHeight = false;
    for (std::size_t i = 0u; i < layerCount; ++i) {
        const auto& layer = terrain.Layers[i];
        albPaths[i] = layer.AlbedoPath;
        nrmPaths[i] = layer.NormalPath;
        ormPaths[i] = layer.ORMPath;
        if (!layer.HeightPath.empty() || layer.HasSeparateMaps) {
            anySpecialOrmOrHeight = true;
        }
        if ((layer.ReliefMode == 2u || layer.ReliefMode == 3u) && layer.DisplacementMagnitude > 1e-5f) {
            anyTessHeight = true;
        }
        albFallback[i] = {FloatToByte(layer.GroundAlbedoRGB[0]), FloatToByte(layer.GroundAlbedoRGB[1]),
                          FloatToByte(layer.GroundAlbedoRGB[2]), 255u};
        nrmFallback[i] = {128u, 128u, 255u, 255u};
        ormFallback[i] = {255u, FloatToByte(layer.RoughnessScale), FloatToByte(layer.MetallicScale), 255u};
    }
    (void)TryCreateOrFallbackMaterialArray(procGeo, assetIO, owner, terrain.SceneId, terrain.AlbedoArrayTexId, albPaths, true, albFallback);
    (void)TryCreateOrFallbackMaterialArray(procGeo, assetIO, owner, terrain.SceneId, terrain.NormalArrayTexId, nrmPaths, false, nrmFallback);

    std::uint32_t builtOrmW = 1u;
    std::uint32_t builtOrmH = 1u;
    std::vector<std::uint8_t> builtOrmPacked;
    if (!anySpecialOrmOrHeight && !anyTessHeight) {
        (void)TryCreateOrFallbackMaterialArray(procGeo, assetIO, owner, terrain.SceneId, terrain.ORMArrayTexId, ormPaths, false, ormFallback);
    } else if (procGeo->UpsertProceduralTexture) {
        std::vector<DecodedLayerRgba8> decodedOrm(layerCount), decodedAo(layerCount), decodedRgh(layerCount),
            decodedMet(layerCount), decodedHgt(layerCount);
        std::uint32_t targetW = 0u, targetH = 0u;
        auto probeSize = [&](const DecodedLayerRgba8& img) {
            if (targetW == 0u && img.Width > 0u && img.Height > 0u) {
                targetW = std::clamp(img.Width, 1u, 1024u);
                targetH = std::clamp(img.Height, 1u, 1024u);
            }
        };
        for (std::size_t i = 0u; i < layerCount; ++i) {
            const auto& l = terrain.Layers[i];
            if (!l.ORMPath.empty() && TryDecodeVfsLayerImage(assetIO, owner, l.ORMPath, decodedOrm[i])) probeSize(decodedOrm[i]);
            if (l.ORMPath.empty() && l.HasSeparateMaps) {
                if (!l.SeparateAOPath.empty() && TryDecodeVfsLayerImage(assetIO, owner, l.SeparateAOPath, decodedAo[i])) probeSize(decodedAo[i]);
                if (!l.SeparateRoughnessPath.empty() && TryDecodeVfsLayerImage(assetIO, owner, l.SeparateRoughnessPath, decodedRgh[i])) probeSize(decodedRgh[i]);
                if (!l.SeparateMetallicPath.empty() && TryDecodeVfsLayerImage(assetIO, owner, l.SeparateMetallicPath, decodedMet[i])) probeSize(decodedMet[i]);
            }
            if (!l.HeightPath.empty() && TryDecodeVfsLayerImage(assetIO, owner, l.HeightPath, decodedHgt[i])) probeSize(decodedHgt[i]);
        }
        builtOrmW = (targetW > 0u) ? targetW : 1u;
        builtOrmH = (targetH > 0u) ? targetH : 1u;
        const std::size_t sliceBytes = static_cast<std::size_t>(builtOrmW) * builtOrmH * 4u;
        builtOrmPacked.assign(sliceBytes * layerCount, 255u);
        std::vector<std::uint8_t> tmpBuf(sliceBytes, 0u);

        for (std::size_t i = 0u; i < layerCount; ++i) {
            std::uint8_t* dst = builtOrmPacked.data() + i * sliceBytes;
            const auto& fb = ormFallback[i];
            if (!decodedOrm[i].Pixels.empty()) {
                ResampleRgba8Bilinear(decodedOrm[i], builtOrmW, builtOrmH, dst);
            } else {
                for (std::size_t p = 0u; p < sliceBytes; p += 4u) {
                    dst[p + 0u] = fb[0];
                    dst[p + 1u] = fb[1];
                    dst[p + 2u] = fb[2];
                    dst[p + 3u] = 255u;
                }
                if (!decodedAo[i].Pixels.empty()) {
                    ResampleRgba8Bilinear(decodedAo[i], builtOrmW, builtOrmH, tmpBuf.data());
                    for (std::size_t p = 0u; p < sliceBytes; p += 4u) dst[p + 0u] = tmpBuf[p];
                }
                if (!decodedRgh[i].Pixels.empty()) {
                    ResampleRgba8Bilinear(decodedRgh[i], builtOrmW, builtOrmH, tmpBuf.data());
                    for (std::size_t p = 0u; p < sliceBytes; p += 4u) dst[p + 1u] = tmpBuf[p];
                }
                if (!decodedMet[i].Pixels.empty()) {
                    ResampleRgba8Bilinear(decodedMet[i], builtOrmW, builtOrmH, tmpBuf.data());
                    for (std::size_t p = 0u; p < sliceBytes; p += 4u) dst[p + 2u] = tmpBuf[p];
                }
            }
            if (!decodedHgt[i].Pixels.empty()) {
                ResampleRgba8Bilinear(decodedHgt[i], builtOrmW, builtOrmH, tmpBuf.data());
                for (std::size_t p = 0u; p < sliceBytes; p += 4u) {
                    const float hn = static_cast<float>(tmpBuf[p]) / 255.0f;
                    dst[p + 3u] = static_cast<std::uint8_t>(std::clamp(std::lround(hn * 250.0f), 0l, 250l));
                }
            }
        }
        Kite::SDK::ProceduralTextureDescPOD desc{};
        desc.StructSize = sizeof(desc);
        desc.Version = Kite::SDK::Version;
        desc.Width = builtOrmW;
        desc.Height = builtOrmH;
        desc.ArrayLayers = static_cast<std::uint32_t>(layerCount);
        desc.Format = Kite::SDK::ProceduralTextureFormat::RGBA8_UNORM;
        desc.IsTextureArray = 1u;
        desc.SRGB = 0u;
        desc.PixelData = builtOrmPacked.data();
        desc.ByteSize = builtOrmPacked.size();
        (void)procGeo->UpsertProceduralTexture(
            procGeo->User, owner, terrain.SceneId, terrain.ORMArrayTexId, &desc, &terrain.ORMArrayTexId);
    }

    if (anyTessHeight && procGeo->UpsertProceduralTexture) {
        // Pack all layers [0..7] height channels into a 4x2 2D atlas for compute tessellation.
        const std::uint32_t cellW = std::clamp(builtOrmW, 16u, 256u);
        const std::uint32_t cellH = std::clamp(builtOrmH, 16u, 256u);
        const std::uint32_t atlasW = cellW * 4u;
        const std::uint32_t atlasH = cellH * 2u;
        std::vector<std::uint8_t> hAtlas(static_cast<std::size_t>(atlasW) * atlasH * 4u, 128u);
        for (std::size_t p = 0u; p < hAtlas.size(); p += 4u) hAtlas[p + 3u] = 255u;

        const std::size_t ormSliceBytes = static_cast<std::size_t>(builtOrmW) * builtOrmH * 4u;
        for (std::size_t li = 0u; li < std::min<std::size_t>(layerCount, 8u); ++li) {
            const std::uint32_t gx = static_cast<std::uint32_t>(li & 3u);
            const std::uint32_t gz = static_cast<std::uint32_t>(li >> 2u);
            const std::uint8_t* srcSlice = (builtOrmPacked.size() >= (li + 1u) * ormSliceBytes)
                ? (builtOrmPacked.data() + li * ormSliceBytes)
                : nullptr;
            for (std::uint32_t y = 0u; y < cellH; ++y) {
                const std::uint32_t sy = std::min(builtOrmH - 1u, (y * builtOrmH) / cellH);
                for (std::uint32_t x = 0u; x < cellW; ++x) {
                    const std::uint32_t sx = std::min(builtOrmW - 1u, (x * builtOrmW) / cellW);
                    std::uint8_t hByte = 128u;
                    if (srcSlice) {
                        const std::uint8_t aByte = srcSlice[(static_cast<std::size_t>(sy) * builtOrmW + sx) * 4u + 3u];
                        if (aByte < 253u) {
                            const float h = std::clamp(static_cast<float>(aByte) / 250.0f, 0.0f, 1.0f);
                            hByte = FloatToByte(h);
                        }
                    }
                    const std::size_t dstOff =
                        (static_cast<std::size_t>(gz * cellH + y) * atlasW + (gx * cellW + x)) * 4u;
                    hAtlas[dstOff + 0u] = hByte;
                    hAtlas[dstOff + 1u] = hByte;
                    hAtlas[dstOff + 2u] = hByte;
                    hAtlas[dstOff + 3u] = 255u;
                }
            }
        }
        Kite::SDK::ProceduralTextureDescPOD desc{};
        desc.StructSize = sizeof(desc);
        desc.Version = Kite::SDK::Version;
        desc.Width = atlasW;
        desc.Height = atlasH;
        desc.ArrayLayers = 1u;
        desc.Format = Kite::SDK::ProceduralTextureFormat::RGBA8_UNORM;
        desc.IsTextureArray = 0u;
        desc.SRGB = 0u;
        desc.PixelData = hAtlas.data();
        desc.ByteSize = hAtlas.size();
        (void)procGeo->UpsertProceduralTexture(
            procGeo->User, owner, terrain.SceneId, terrain.TessHeightAtlasTexId, &desc, &terrain.TessHeightAtlasTexId);
    }

    terrain.MaterialArraysDirty = false;
}

bool TerrainMeshBuilder::EnsureSplatPoolAllocated(const Kite::SDK::ProceduralGeometryService* procGeo,
                                                  std::uint64_t owner,
                                                  NativeTerrain& terrain,
                                                  std::uint32_t desiredSlices) {
    if (!procGeo || terrain.SceneId == 0u) return false;
    const std::uint32_t cap = std::clamp(desiredSlices, 1u, TerrainSplatPool::kMaxSlices);
    const std::uint32_t res = std::max(1u, terrain.SplatResolutionPerChunk);
    if (terrain.Splat0ArrayTexId != 0u &&
        terrain.Splat1ArrayTexId != 0u &&
        terrain.SplatPool.Capacity >= cap &&
        terrain.SplatPool.SplatRes == res) {
        return true;
    }
    terrain.SplatPool.Configure(cap, res);
    const bool ok0 = AllocateBlankSplatPoolTexture(procGeo, owner, terrain.SceneId, terrain.Splat0ArrayTexId, res, cap, false);
    const bool ok1 = AllocateBlankSplatPoolTexture(procGeo, owner, terrain.SceneId, terrain.Splat1ArrayTexId, res, cap, true);
    return ok0 && ok1;
}

std::uint64_t TerrainMeshBuilder::UploadSingleChunkProxy(const Kite::SDK::ProceduralGeometryService* procGeo,
                                                           std::uint64_t owner,
                                                           NativeTerrain& terrain,
                                                           const BuiltTerrainChunk& built,
                                                           std::uint64_t existingProxyId,
                                                           const StreamedChunkPayload* payload,
                                                           const Kite::SDK::AssetIOService* assetIO) {
    if (!procGeo || terrain.SceneId == 0u || terrain.EntityId == 0u) return existingProxyId;
    if (!built.HasAnyGeometry) {
        DestroySingleChunkProxy(procGeo, owner, terrain.SceneId, existingProxyId);
        return 0u;
    }

    EnsureMaterialArrays(procGeo, owner, terrain, assetIO);
    const std::uint32_t poolCapacity = std::clamp(std::max<std::uint32_t>(terrain.ChunkCount(), 1u), 1u, TerrainSplatPool::kMaxSlices);
    (void)EnsureSplatPoolAllocated(procGeo, owner, terrain, poolCapacity);

    const std::uint32_t sliceIdx = terrain.SplatPool.AcquireSlice(built.ChunkIndex);
    if (payload) {
        const std::uint32_t res = std::max(1u, terrain.SplatResolutionPerChunk);
        const std::size_t expectedBytes = static_cast<std::size_t>(res) * res * 4u;
        if (payload->Splat0RGBA.size() == expectedBytes) {
            UploadSliceBytes(procGeo, owner, terrain.SceneId, terrain.Splat0ArrayTexId, sliceIdx, res,
                             payload->Splat0RGBA.data(), expectedBytes);
        }
        if (payload->Splat1RGBA.size() == expectedBytes) {
            UploadSliceBytes(procGeo, owner, terrain.SceneId, terrain.Splat1ArrayTexId, sliceIdx, res,
                             payload->Splat1RGBA.data(), expectedBytes);
        }
    }

    std::uint64_t proxyId = existingProxyId;
    if (proxyId == 0u && procGeo->CreateMeshProxy) {
        Kite::SDK::ProceduralMeshProxyDescPOD desc{};
        desc.StructSize = sizeof(desc);
        desc.Version = Kite::SDK::Version;
        desc.AttachedEntity = {terrain.SceneId, terrain.EntityId};
        desc.RotationWxyz[0] = 1.0f;
        desc.Scale[0] = desc.Scale[1] = desc.Scale[2] = 1.0f;
        std::memcpy(desc.LocalBoundsMin, built.LocalBoundsMin.data(), sizeof(desc.LocalBoundsMin));
        std::memcpy(desc.LocalBoundsMax, built.LocalBoundsMax.data(), sizeof(desc.LocalBoundsMax));
        desc.UseEntityTransform = 1u;
        desc.Visible = 1u;
        desc.CastsShadows = 1u;
        desc.MaterialPath = terrain.MaterialPath.empty() ? nullptr : terrain.MaterialPath.c_str();
        (void)procGeo->CreateMeshProxy(procGeo->User, owner, terrain.SceneId, &desc, &proxyId);
    } else if (proxyId != 0u && procGeo->SetProxyTransformAndBounds) {
        const float zeroPos[3]{0.0f, 0.0f, 0.0f};
        const float identRot[4]{1.0f, 0.0f, 0.0f, 0.0f};
        const float oneScale[3]{1.0f, 1.0f, 1.0f};
        (void)procGeo->SetProxyTransformAndBounds(
            procGeo->User, owner, terrain.SceneId, proxyId,
            zeroPos, identRot, oneScale,
            built.LocalBoundsMin.data(), built.LocalBoundsMax.data(), true);
    }

    if (proxyId != 0u) {
        UploadChunkLodChain(procGeo, owner, terrain.SceneId, proxyId, built);
        UploadProxyMaterialOverrides(procGeo, owner, terrain, proxyId, sliceIdx, built.ChunkIndex);
    }
    return proxyId;
}

void TerrainMeshBuilder::DestroySingleChunkProxy(const Kite::SDK::ProceduralGeometryService* procGeo,
                                                 std::uint64_t owner,
                                                 std::uint64_t sceneId,
                                                 std::uint64_t& inOutProxyId) {
    if (inOutProxyId != 0u && procGeo && procGeo->DestroyMeshProxy && sceneId != 0u) {
        (void)procGeo->DestroyMeshProxy(procGeo->User, owner, sceneId, inOutProxyId);
    }
    inOutProxyId = 0u;
}

void TerrainMeshBuilder::SyncChunkMeshesAndMaterials(const Kite::SDK::RuntimeServices*,
                                                     const Kite::SDK::ProceduralGeometryService* procGeo,
                                                     std::uint64_t owner,
                                                     NativeTerrain& terrain,
                                                     bool forceAllChunks,
                                                     const Kite::SDK::AssetIOService* assetIO) {
    if (!procGeo || terrain.SceneId == 0u || terrain.EntityId == 0u || !terrain.Valid()) {
        return;
    }

    terrain.EnsureRuntimeStorage(false);
    const std::uint32_t cxCount = terrain.ChunksX();
    const std::uint32_t czCount = terrain.ChunksZ();
    const std::uint32_t totalChunks = cxCount * czCount;
    if (totalChunks == 0u) return;

    EnsureMaterialArrays(procGeo, owner, terrain, assetIO);

    bool anySplatDirty = forceAllChunks || terrain.SplatsDirty || terrain.Splat0ArrayTexId == 0u || terrain.Splat1ArrayTexId == 0u;
    if (!anySplatDirty) {
        for (const auto& c : terrain.Chunks) {
            if ((c.DirtyFlags & 0x4u) != 0u) {
                anySplatDirty = true;
                break;
            }
        }
    }
    if (anySplatDirty) {
        SyncSplatTextureArrays(procGeo, owner, terrain, forceAllChunks);
    }

    for (std::uint32_t cz = 0u; cz < czCount; ++cz) {
        for (std::uint32_t cx = 0u; cx < cxCount; ++cx) {
            const std::uint32_t idx = cz * cxCount + cx;
            auto& chunkState = terrain.Chunks[idx];
            const bool needsGeometry = forceAllChunks ||
                                       chunkState.RenderProxyId == 0u ||
                                       (chunkState.DirtyFlags & 0x3u) != 0u;
            const bool needsMaterial = forceAllChunks ||
                                       (chunkState.DirtyFlags & 0x4u) != 0u;
            if (!needsGeometry && !needsMaterial) continue;

            if (needsGeometry) {
                const BuiltTerrainChunk built = BuildChunk(terrain, cx, cz);
                if (!built.HasAnyGeometry) {
                    DestroySingleChunkProxy(procGeo, owner, terrain.SceneId, chunkState.RenderProxyId);
                    chunkState.DirtyFlags &= ~0x7u;
                    continue;
                }
                if (chunkState.RenderProxyId == 0u && procGeo->CreateMeshProxy) {
                    Kite::SDK::ProceduralMeshProxyDescPOD desc{};
                    desc.StructSize = sizeof(desc);
                    desc.Version = Kite::SDK::Version;
                    desc.AttachedEntity = {terrain.SceneId, terrain.EntityId};
                    desc.RotationWxyz[0] = 1.0f;
                    desc.Scale[0] = desc.Scale[1] = desc.Scale[2] = 1.0f;
                    std::memcpy(desc.LocalBoundsMin, built.LocalBoundsMin.data(), sizeof(desc.LocalBoundsMin));
                    std::memcpy(desc.LocalBoundsMax, built.LocalBoundsMax.data(), sizeof(desc.LocalBoundsMax));
                    desc.UseEntityTransform = 1u;
                    desc.Visible = 1u;
                    desc.CastsShadows = 1u;
                    desc.MaterialPath = terrain.MaterialPath.empty() ? nullptr : terrain.MaterialPath.c_str();
                    (void)procGeo->CreateMeshProxy(procGeo->User, owner, terrain.SceneId, &desc, &chunkState.RenderProxyId);
                } else if (chunkState.RenderProxyId != 0u && procGeo->SetProxyTransformAndBounds) {
                    const float zeroPos[3]{0.0f, 0.0f, 0.0f};
                    const float identRot[4]{1.0f, 0.0f, 0.0f, 0.0f};
                    const float oneScale[3]{1.0f, 1.0f, 1.0f};
                    (void)procGeo->SetProxyTransformAndBounds(
                        procGeo->User, owner, terrain.SceneId, chunkState.RenderProxyId,
                        zeroPos, identRot, oneScale, built.LocalBoundsMin.data(), built.LocalBoundsMax.data(), true);
                }
                if (chunkState.RenderProxyId != 0u) {
                    UploadChunkLodChain(procGeo, owner, terrain.SceneId, chunkState.RenderProxyId, built);
                }
            }

            if (chunkState.RenderProxyId != 0u) {
                const std::uint32_t sliceIdx = terrain.SplatPool.AcquireSlice(idx);
                UploadProxyMaterialOverrides(procGeo, owner, terrain, chunkState.RenderProxyId, sliceIdx, idx);
            }
            chunkState.DirtyFlags &= ~0x7u;
        }
    }
}

void TerrainMeshBuilder::DestroyRenderHandles(const Kite::SDK::ProceduralGeometryService* procGeo,
                                              std::uint64_t owner,
                                              NativeTerrain& terrain) {
    terrain.SplatPool.Reset();
    if (!procGeo || terrain.SceneId == 0u) {
        for (auto& c : terrain.Chunks) c.RenderProxyId = 0u;
        terrain.AlbedoArrayTexId = 0u;
        terrain.NormalArrayTexId = 0u;
        terrain.ORMArrayTexId = 0u;
        terrain.Splat0ArrayTexId = 0u;
        terrain.Splat1ArrayTexId = 0u;
        terrain.TessHeightAtlasTexId = 0u;
        terrain.Splat0Atlas2DTexId = 0u;
        terrain.Splat1Atlas2DTexId = 0u;
        return;
    }

    if (procGeo->DestroyMeshProxy) {
        for (auto& c : terrain.Chunks) {
            if (c.RenderProxyId != 0u) {
                procGeo->DestroyMeshProxy(procGeo->User, owner, terrain.SceneId, c.RenderProxyId);
                c.RenderProxyId = 0u;
            }
        }
    }
    if (procGeo->DestroyProceduralTexture) {
        auto destroyTex = [&](std::uint64_t& id) {
            if (id != 0u) {
                procGeo->DestroyProceduralTexture(procGeo->User, owner, terrain.SceneId, id);
                id = 0u;
            }
        };
        destroyTex(terrain.AlbedoArrayTexId);
        destroyTex(terrain.NormalArrayTexId);
        destroyTex(terrain.ORMArrayTexId);
        destroyTex(terrain.Splat0ArrayTexId);
        destroyTex(terrain.Splat1ArrayTexId);
        destroyTex(terrain.TessHeightAtlasTexId);
        destroyTex(terrain.Splat0Atlas2DTexId);
        destroyTex(terrain.Splat1Atlas2DTexId);
    }
}

} // namespace KiteTerrain
