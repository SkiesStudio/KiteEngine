#include <KiteTerrain/TerrainLayerStack.hpp>
#include <KiteTerrain/NativeTerrain.hpp>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <unordered_set>

namespace KiteTerrain {
namespace {

std::array<std::uint8_t, 8> QuantizeSplatSum255(const std::array<float, 8>& weights, std::uint32_t activeLayers) noexcept {
    const std::uint32_t n = std::clamp(activeLayers, 1u, 8u);
    float sum = 0.0f;
    for (std::uint32_t i = 0u; i < n; ++i) {
        sum += std::max(0.0f, weights[i]);
    }
    std::array<std::uint8_t, 8> out{};
    if (sum <= 1e-6f) {
        out[0] = 255u;
        return out;
    }
    std::array<float, 8> frac{};
    int total = 0;
    for (std::uint32_t i = 0u; i < n; ++i) {
        const float scaled = (std::max(0.0f, weights[i]) / sum) * 255.0f;
        const int floored = static_cast<int>(std::floor(scaled));
        out[i] = static_cast<std::uint8_t>(std::clamp(floored, 0, 255));
        frac[i] = scaled - static_cast<float>(floored);
        total += out[i];
    }
    while (total < 255) {
        std::uint32_t best = 0u;
        for (std::uint32_t i = 1u; i < n; ++i) {
            if (frac[i] > frac[best]) best = i;
        }
        ++out[best];
        frac[best] = -1.0f;
        ++total;
    }
    while (total > 255) {
        std::uint32_t best = 0u;
        for (std::uint32_t i = 1u; i < n; ++i) {
            if (out[i] > 0u && frac[i] < frac[best]) best = i;
        }
        if (out[best] == 0u) break;
        --out[best];
        frac[best] = 2.0f;
        --total;
    }
    return out;
}

} // namespace

void TerrainLayerStack::Clear() noexcept {
    Initialized = false;
    NextLayerId = 1u;
    ActiveLayerId = 0u;
    EditBatchDepth = 0u;
    BaseHeights.clear();
    BaseSplat0.clear();
    BaseSplat1.clear();
    EditLayers.clear();
    BatchDirtyChunks.clear();
}

void TerrainLayerStack::BeginEditBatch() noexcept {
    ++EditBatchDepth;
}

void TerrainLayerStack::MarkBatchChunkDirty(std::uint32_t chunkIdx) {
    BatchDirtyChunks.push_back(chunkIdx);
}

void TerrainLayerStack::MarkBatchVertexDirty(const NativeTerrain& terrain, std::uint32_t vx, std::uint32_t vz) {
    const std::uint32_t cxCount = terrain.ChunksX();
    const std::uint32_t czCount = terrain.ChunksZ();
    if (cxCount == 0u || czCount == 0u) return;
    const std::uint32_t step = (terrain.ChunkSize > 1u) ? (terrain.ChunkSize - 1u) : 1u;
    const std::uint32_t minCx = (vx > 0u && (vx % step) == 0u) ? ((vx / step) - 1u) : std::min(vx / step, cxCount - 1u);
    const std::uint32_t maxCx = std::min(vx / step, cxCount - 1u);
    const std::uint32_t minCz = (vz > 0u && (vz % step) == 0u) ? ((vz / step) - 1u) : std::min(vz / step, czCount - 1u);
    const std::uint32_t maxCz = std::min(vz / step, czCount - 1u);
    for (std::uint32_t cz = minCz; cz <= maxCz; ++cz) {
        for (std::uint32_t cx = minCx; cx <= maxCx; ++cx) {
            BatchDirtyChunks.push_back(cz * cxCount + cx);
        }
    }
}

bool TerrainLayerStack::EndEditBatch(NativeTerrain& terrain) {
    if (EditBatchDepth == 0u) return false;
    --EditBatchDepth;
    if (EditBatchDepth > 0u || BatchDirtyChunks.empty()) {
        return false;
    }
    std::sort(BatchDirtyChunks.begin(), BatchDirtyChunks.end());
    BatchDirtyChunks.erase(std::unique(BatchDirtyChunks.begin(), BatchDirtyChunks.end()), BatchDirtyChunks.end());
    std::vector<std::uint32_t> toRecomposite = std::move(BatchDirtyChunks);
    BatchDirtyChunks.clear();
    RecompositeChunks(terrain, toRecomposite);
    return true;
}

void TerrainLayerStack::EnsureBaseCaptured(const NativeTerrain& terrain) {
    const std::size_t vertCount = static_cast<std::size_t>(terrain.Width) * terrain.Depth;
    if (vertCount == 0u) return;
    if (!Initialized || BaseHeights.size() != vertCount) {
        if (terrain.Heights.size() == vertCount) {
            BaseHeights = terrain.Heights;
        } else {
            BaseHeights.assign(vertCount, 0.0f);
        }
        Initialized = true;
    }
}

void TerrainLayerStack::EnsureBaseSplatsCaptured(const NativeTerrain& terrain) {
    const std::uint32_t chunkCount = terrain.ChunkCount();
    const std::size_t splatBytes =
        static_cast<std::size_t>(terrain.SplatResolutionPerChunk) * terrain.SplatResolutionPerChunk * 4u;
    if (chunkCount == 0u || splatBytes == 0u) return;
    if (BaseSplat0.size() != chunkCount || BaseSplat1.size() != chunkCount) {
        BaseSplat0.resize(chunkCount);
        BaseSplat1.resize(chunkCount);
        for (std::uint32_t i = 0u; i < chunkCount; ++i) {
            if (i < terrain.Chunks.size() &&
                terrain.Chunks[i].Splat0RGBA.size() == splatBytes &&
                terrain.Chunks[i].Splat1RGBA.size() == splatBytes) {
                BaseSplat0[i] = terrain.Chunks[i].Splat0RGBA;
                BaseSplat1[i] = terrain.Chunks[i].Splat1RGBA;
            } else {
                BaseSplat0[i].assign(splatBytes, 0u);
                for (std::size_t p = 0u; p < splatBytes; p += 4u) BaseSplat0[i][p] = 255u;
                BaseSplat1[i].assign(splatBytes, 0u);
            }
        }
    } else {
        for (std::uint32_t i = 0u; i < chunkCount; ++i) {
            if (BaseSplat0[i].size() != splatBytes && i < terrain.Chunks.size() &&
                terrain.Chunks[i].Splat0RGBA.size() == splatBytes) {
                BaseSplat0[i] = terrain.Chunks[i].Splat0RGBA;
            }
            if (BaseSplat1[i].size() != splatBytes && i < terrain.Chunks.size() &&
                terrain.Chunks[i].Splat1RGBA.size() == splatBytes) {
                BaseSplat1[i] = terrain.Chunks[i].Splat1RGBA;
            }
        }
    }
}

std::uint32_t TerrainLayerStack::CreateLayer(const char* name,
                                             TerrainEditLayerKind kind,
                                             TerrainLayerBlendMode blendMode,
                                             float opacity,
                                             std::uint64_t linkedSplineUUID) {
    if (NextLayerId == 0u) NextLayerId = 1u;
    TerrainEditLayer layer{};
    layer.LayerId = NextLayerId++;
    layer.Name = (name && name[0] != '\0') ? std::string(name) : ("Layer " + std::to_string(layer.LayerId));
    layer.Kind = kind;
    layer.BlendMode = blendMode;
    layer.Opacity = std::clamp(opacity, 0.0f, 1.0f);
    layer.Flags = TerrainLayerFlag_Visible;
    layer.LinkedSplineUUID = linkedSplineUUID;
    EditLayers.push_back(std::move(layer));
    return EditLayers.back().LayerId;
}

bool TerrainLayerStack::RemoveLayer(std::uint32_t layerId) {
    if (layerId == 0u) return false;
    auto it = std::find_if(EditLayers.begin(), EditLayers.end(),
                           [layerId](const TerrainEditLayer& l) { return l.LayerId == layerId; });
    if (it == EditLayers.end()) return false;
    EditLayers.erase(it);
    if (ActiveLayerId == layerId) {
        ActiveLayerId = 0u;
    }
    return true;
}

TerrainEditLayer* TerrainLayerStack::FindLayer(std::uint32_t layerId) noexcept {
    for (auto& l : EditLayers) {
        if (l.LayerId == layerId) return &l;
    }
    return nullptr;
}

const TerrainEditLayer* TerrainLayerStack::FindLayer(std::uint32_t layerId) const noexcept {
    for (const auto& l : EditLayers) {
        if (l.LayerId == layerId) return &l;
    }
    return nullptr;
}

TerrainEditLayer* TerrainLayerStack::FindLayerBySpline(std::uint64_t splineUUID) noexcept {
    if (splineUUID == 0u) return nullptr;
    for (auto& l : EditLayers) {
        if (l.Kind == TerrainEditLayerKind::SplineCarve && l.LinkedSplineUUID == splineUUID) return &l;
    }
    return nullptr;
}

const TerrainEditLayer* TerrainLayerStack::FindLayerBySpline(std::uint64_t splineUUID) const noexcept {
    if (splineUUID == 0u) return nullptr;
    for (const auto& l : EditLayers) {
        if (l.Kind == TerrainEditLayerKind::SplineCarve && l.LinkedSplineUUID == splineUUID) return &l;
    }
    return nullptr;
}

bool TerrainLayerStack::MoveLayerOrder(std::uint32_t layerId, std::size_t newIndex) {
    auto it = std::find_if(EditLayers.begin(), EditLayers.end(),
                           [layerId](const TerrainEditLayer& l) { return l.LayerId == layerId; });
    if (it == EditLayers.end() || EditLayers.empty()) return false;
    const std::size_t oldIndex = static_cast<std::size_t>(std::distance(EditLayers.begin(), it));
    const std::size_t clampedNew = std::min(newIndex, EditLayers.size() - 1u);
    if (oldIndex == clampedNew) return true;
    TerrainEditLayer moved = std::move(*it);
    EditLayers.erase(it);
    EditLayers.insert(EditLayers.begin() + static_cast<std::ptrdiff_t>(clampedNew), std::move(moved));
    return true;
}

bool TerrainLayerStack::ReadLayerHeightRaw(const NativeTerrain& terrain,
                                           std::uint32_t layerId,
                                           std::uint32_t vx,
                                           std::uint32_t vz,
                                           float& outValue,
                                           std::uint8_t& outMask) const noexcept {
    if (vx >= terrain.Width || vz >= terrain.Depth) return false;
    const std::size_t idx = static_cast<std::size_t>(vz) * terrain.Width + vx;
    if (layerId == 0u) {
        if (Initialized && idx < BaseHeights.size()) {
            outValue = BaseHeights[idx];
        } else if (idx < terrain.Heights.size()) {
            outValue = terrain.Heights[idx];
        } else {
            return false;
        }
        outMask = 255u;
        return true;
    }
    const TerrainEditLayer* layer = FindLayer(layerId);
    if (!layer) return false;
    const std::uint32_t cxCount = terrain.ChunksX();
    const std::uint32_t czCount = terrain.ChunksZ();
    if (cxCount == 0u || czCount == 0u) return false;
    const std::uint32_t step = (terrain.ChunkSize > 1u) ? (terrain.ChunkSize - 1u) : 1u;
    const std::uint32_t cx = std::min(vx / step, cxCount - 1u);
    const std::uint32_t cz = std::min(vz / step, czCount - 1u);
    const std::uint32_t chunkIdx = cz * cxCount + cx;
    const auto it = layer->HeightTiles.find(chunkIdx);
    if (it == layer->HeightTiles.end()) {
        outValue = 0.0f;
        outMask = 0u;
        return true;
    }
    const std::uint32_t lx = vx - cx * step;
    const std::uint32_t lz = vz - cz * step;
    const std::size_t lIdx = static_cast<std::size_t>(lz) * terrain.ChunkSize + lx;
    if (lIdx >= it->second.Values.size()) {
        outValue = 0.0f;
        outMask = 0u;
        return true;
    }
    outValue = it->second.Values[lIdx];
    outMask = it->second.Masks.empty() ? 255u : ((lIdx < it->second.Masks.size()) ? it->second.Masks[lIdx] : 0u);
    return true;
}

bool TerrainLayerStack::ReadLayerSplatRaw(const NativeTerrain& terrain,
                                          std::uint32_t layerId,
                                          std::uint32_t chunkIdx,
                                          std::uint32_t px,
                                          std::uint32_t py,
                                          std::uint8_t outWeights8[8],
                                          std::uint8_t& outMask) const noexcept {
    if (!outWeights8) return false;
    const std::uint32_t res = terrain.SplatResolutionPerChunk;
    if (chunkIdx >= terrain.ChunkCount() || px >= res || py >= res) return false;
    const std::size_t pIdx = static_cast<std::size_t>(py) * res + px;
    const std::size_t rgbaOff = pIdx * 4u;
    if (layerId == 0u) {
        if (chunkIdx < BaseSplat0.size() && chunkIdx < BaseSplat1.size() &&
            rgbaOff + 4u <= BaseSplat0[chunkIdx].size() && rgbaOff + 4u <= BaseSplat1[chunkIdx].size()) {
            std::memcpy(outWeights8, BaseSplat0[chunkIdx].data() + rgbaOff, 4u);
            std::memcpy(outWeights8 + 4u, BaseSplat1[chunkIdx].data() + rgbaOff, 4u);
        } else if (chunkIdx < terrain.Chunks.size() &&
                   rgbaOff + 4u <= terrain.Chunks[chunkIdx].Splat0RGBA.size() &&
                   rgbaOff + 4u <= terrain.Chunks[chunkIdx].Splat1RGBA.size()) {
            std::memcpy(outWeights8, terrain.Chunks[chunkIdx].Splat0RGBA.data() + rgbaOff, 4u);
            std::memcpy(outWeights8 + 4u, terrain.Chunks[chunkIdx].Splat1RGBA.data() + rgbaOff, 4u);
        } else {
            return false;
        }
        outMask = 255u;
        return true;
    }
    const TerrainEditLayer* layer = FindLayer(layerId);
    if (!layer) return false;
    const auto it = layer->SplatTiles.find(chunkIdx);
    if (it == layer->SplatTiles.end() ||
        pIdx * 8u + 8u > it->second.TargetWeights8.size() ||
        pIdx >= it->second.Mask.size()) {
        std::memset(outWeights8, 0, 8u);
        outMask = 0u;
        return true;
    }
    std::memcpy(outWeights8, it->second.TargetWeights8.data() + pIdx * 8u, 8u);
    outMask = it->second.Mask[pIdx];
    return true;
}

bool TerrainLayerStack::WriteHeightDelta(NativeTerrain& terrain,
                                         std::uint32_t layerId,
                                         std::uint32_t vx,
                                         std::uint32_t vz,
                                         float value,
                                         std::uint8_t mask) {
    if (!std::isfinite(value) || vx >= terrain.Width || vz >= terrain.Depth) return false;
    terrain.EnsureRuntimeStorage(false);
    EnsureBaseCaptured(terrain);

    if (layerId == 0u) {
        BaseHeights[static_cast<std::size_t>(vz) * terrain.Width + vx] = value;
        return true;
    }

    TerrainEditLayer* layer = FindLayer(layerId);
    if (!layer || layer->IsLocked()) return false;

    const std::uint32_t cxCount = terrain.ChunksX();
    const std::uint32_t czCount = terrain.ChunksZ();
    if (cxCount == 0u || czCount == 0u) return false;
    const std::uint32_t step = (terrain.ChunkSize > 1u) ? (terrain.ChunkSize - 1u) : 1u;
    const std::size_t tileVerts = static_cast<std::size_t>(terrain.ChunkSize) * terrain.ChunkSize;

    const std::uint32_t minCx = (vx > 0u && (vx % step) == 0u) ? ((vx / step) - 1u) : std::min(vx / step, cxCount - 1u);
    const std::uint32_t maxCx = std::min(vx / step, cxCount - 1u);
    const std::uint32_t minCz = (vz > 0u && (vz % step) == 0u) ? ((vz / step) - 1u) : std::min(vz / step, czCount - 1u);
    const std::uint32_t maxCz = std::min(vz / step, czCount - 1u);

    for (std::uint32_t cz = minCz; cz <= maxCz; ++cz) {
        const std::uint32_t startZ = cz * step;
        for (std::uint32_t cx = minCx; cx <= maxCx; ++cx) {
            const std::uint32_t startX = cx * step;
            const std::uint32_t chunkIdx = cz * cxCount + cx;
            auto& tile = layer->HeightTiles[chunkIdx];
            if (tile.Values.size() != tileVerts) {
                tile.ChunkIndex = chunkIdx;
                tile.Values.assign(tileVerts, 0.0f);
                tile.Masks.assign(tileVerts, 0u);
            } else if (tile.Masks.size() != tileVerts) {
                tile.Masks.assign(tileVerts, 255u);
            }
            const std::uint32_t lx = vx - startX;
            const std::uint32_t lz = vz - startZ;
            const std::size_t localIdx = static_cast<std::size_t>(lz) * terrain.ChunkSize + lx;
            tile.Values[localIdx] = value;
            tile.Masks[localIdx] = mask;
        }
    }
    return true;
}

bool TerrainLayerStack::WriteSplatDelta(NativeTerrain& terrain,
                                        std::uint32_t layerId,
                                        std::uint32_t chunkIdx,
                                        std::uint32_t px,
                                        std::uint32_t py,
                                        const std::uint8_t* targetWeights8,
                                        std::uint8_t mask) {
    if (!targetWeights8) return false;
    terrain.EnsureRuntimeStorage(false);
    EnsureBaseSplatsCaptured(terrain);
    if (chunkIdx >= terrain.ChunkCount()) return false;
    const std::uint32_t res = terrain.SplatResolutionPerChunk;
    if (px >= res || py >= res) return false;

    if (layerId == 0u) {
        const std::size_t rgbaOff = (static_cast<std::size_t>(py) * res + px) * 4u;
        if (chunkIdx < BaseSplat0.size() && rgbaOff + 4u <= BaseSplat0[chunkIdx].size()) {
            std::memcpy(BaseSplat0[chunkIdx].data() + rgbaOff, targetWeights8, 4u);
        }
        if (chunkIdx < BaseSplat1.size() && rgbaOff + 4u <= BaseSplat1[chunkIdx].size()) {
            std::memcpy(BaseSplat1[chunkIdx].data() + rgbaOff, targetWeights8 + 4u, 4u);
        }
        if (EditLayers.empty() && chunkIdx < terrain.Chunks.size()) {
            auto& c = terrain.Chunks[chunkIdx];
            if (rgbaOff + 4u <= c.Splat0RGBA.size() && rgbaOff + 4u <= c.Splat1RGBA.size()) {
                std::memcpy(c.Splat0RGBA.data() + rgbaOff, targetWeights8, 4u);
                std::memcpy(c.Splat1RGBA.data() + rgbaOff, targetWeights8 + 4u, 4u);
                c.DirtyFlags |= (0x4u | (0x4u << 3u));
                terrain.SplatsDirty = true;
            }
        }
        return true;
    }

    TerrainEditLayer* layer = FindLayer(layerId);
    if (!layer || layer->IsLocked()) return false;

    const std::size_t pixelCount = static_cast<std::size_t>(res) * res;
    auto& tile = layer->SplatTiles[chunkIdx];
    if (tile.TargetWeights8.size() != pixelCount * 8u || tile.Mask.size() != pixelCount) {
        tile.ChunkIndex = chunkIdx;
        tile.TargetWeights8.assign(pixelCount * 8u, 0u);
        tile.Mask.assign(pixelCount, 0u);
    }
    const std::size_t pIdx = static_cast<std::size_t>(py) * res + px;
    std::memcpy(tile.TargetWeights8.data() + pIdx * 8u, targetWeights8, 8u);
    tile.Mask[pIdx] = mask;
    return true;
}

std::vector<std::uint32_t> TerrainLayerStack::CollectLayerAffectedChunks(const NativeTerrain& terrain,
                                                                         const TerrainEditLayer& layer) const {
    const std::uint32_t total = terrain.ChunkCount();
    std::vector<std::uint32_t> out;
    out.reserve(layer.HeightTiles.size() + layer.SplatTiles.size());
    std::unordered_set<std::uint32_t> seen;
    for (const auto& [cid, _] : layer.HeightTiles) {
        if (cid < total && seen.insert(cid).second) out.push_back(cid);
    }
    for (const auto& [cid, _] : layer.SplatTiles) {
        if (cid < total && seen.insert(cid).second) out.push_back(cid);
    }
    std::sort(out.begin(), out.end());
    return out;
}

void TerrainLayerStack::RecompositeChunks(NativeTerrain& terrain,
                                          const std::vector<std::uint32_t>& chunkIndices) const {
    if (!terrain.Valid() || chunkIndices.empty()) return;
    terrain.EnsureRuntimeStorage(false);

    const std::uint32_t cxCount = terrain.ChunksX();
    const std::uint32_t czCount = terrain.ChunksZ();
    const std::uint32_t totalChunks = cxCount * czCount;
    if (totalChunks == 0u) return;

    const bool hasBaseH = (BaseHeights.size() == terrain.Heights.size());
    const bool hasBaseS = (BaseSplat0.size() == totalChunks && BaseSplat1.size() == totalChunks);

    bool anySolo = false;
    for (const auto& layer : EditLayers) {
        if (layer.IsSolo()) {
            anySolo = true;
            break;
        }
    }

    const std::uint32_t step = (terrain.ChunkSize > 1u) ? (terrain.ChunkSize - 1u) : 1u;
    const std::uint32_t res = terrain.SplatResolutionPerChunk;
    const std::size_t splatBytes = static_cast<std::size_t>(res) * res * 4u;
    const std::uint32_t activeTexLayers = static_cast<std::uint32_t>(std::min<std::size_t>(terrain.Layers.size(), 8u));

    std::vector<const TerrainEditLayer*> activeEditLayers;
    activeEditLayers.reserve(EditLayers.size());
    for (const auto& layer : EditLayers) {
        const bool contribute = anySolo ? layer.IsSolo() : layer.IsVisible();
        if (contribute && layer.Opacity > 0.0f) {
            activeEditLayers.push_back(&layer);
        }
    }

    std::vector<std::uint8_t> deduped(totalChunks, 0u);
    for (std::uint32_t chunkIdx : chunkIndices) {
        if (chunkIdx >= totalChunks || deduped[chunkIdx] != 0u) continue;
        deduped[chunkIdx] = 1u;

        const std::uint32_t cz = chunkIdx / cxCount;
        const std::uint32_t cx = chunkIdx % cxCount;
        const std::uint32_t startX = cx * step;
        const std::uint32_t startZ = cz * step;
        const std::uint32_t endX = std::min(startX + step, terrain.Width - 1u);
        const std::uint32_t endZ = std::min(startZ + step, terrain.Depth - 1u);

        if (hasBaseH) {
            for (std::uint32_t gz = startZ; gz <= endZ; ++gz) {
                const std::uint32_t lz = gz - startZ;
                for (std::uint32_t gx = startX; gx <= endX; ++gx) {
                    const std::uint32_t lx = gx - startX;
                    const std::size_t gIdx = static_cast<std::size_t>(gz) * terrain.Width + gx;
                    const std::size_t lIdx = static_cast<std::size_t>(lz) * terrain.ChunkSize + lx;
                    float h = BaseHeights[gIdx];
                    for (const TerrainEditLayer* layer : activeEditLayers) {
                        const auto it = layer->HeightTiles.find(chunkIdx);
                        if (it == layer->HeightTiles.end()) continue;
                        const TerrainChunkHeightTile& tile = it->second;
                        if (lIdx >= tile.Values.size()) continue;
                        const std::uint8_t maskU8 = tile.Masks.empty()
                            ? 255u
                            : ((lIdx < tile.Masks.size()) ? tile.Masks[lIdx] : 0u);
                        if (maskU8 == 0u) continue;
                        const float w = (static_cast<float>(maskU8) / 255.0f) * std::clamp(layer->Opacity, 0.0f, 1.0f);
                        const float val = tile.Values[lIdx];
                        switch (layer->BlendMode) {
                        case TerrainLayerBlendMode::Add:
                            h += val * w;
                            break;
                        case TerrainLayerBlendMode::Max:
                            h += std::max(0.0f, val - h) * w;
                            break;
                        case TerrainLayerBlendMode::Min:
                            h += std::min(0.0f, val - h) * w;
                            break;
                        case TerrainLayerBlendMode::Alpha:
                            h += (val - h) * w;
                            break;
                        }
                    }
                    terrain.Heights[gIdx] = h;
                }
            }
            terrain.Chunks[chunkIdx].DirtyFlags |= (0x1u | (0x1u << 3u));
        }

        if (hasBaseS && BaseSplat0[chunkIdx].size() == splatBytes && BaseSplat1[chunkIdx].size() == splatBytes) {
            auto& dstChunk = terrain.Chunks[chunkIdx];
            bool anySplatLayerTouchedChunk = false;
            for (const TerrainEditLayer* layer : activeEditLayers) {
                if (layer->SplatTiles.find(chunkIdx) != layer->SplatTiles.end()) {
                    anySplatLayerTouchedChunk = true;
                    break;
                }
            }
            dstChunk.Splat0RGBA = BaseSplat0[chunkIdx];
            dstChunk.Splat1RGBA = BaseSplat1[chunkIdx];
            if (anySplatLayerTouchedChunk) {
                const std::size_t pixelCount = static_cast<std::size_t>(res) * res;
                for (std::size_t p = 0u; p < pixelCount; ++p) {
                    const std::size_t rgbaOff = p * 4u;
                    std::array<float, 8> fw{};
                    for (std::uint32_t c = 0u; c < 4u; ++c) {
                        fw[c] = static_cast<float>(dstChunk.Splat0RGBA[rgbaOff + c]) / 255.0f;
                        fw[4u + c] = static_cast<float>(dstChunk.Splat1RGBA[rgbaOff + c]) / 255.0f;
                    }
                    bool pixelChanged = false;
                    for (const TerrainEditLayer* layer : activeEditLayers) {
                        const auto it = layer->SplatTiles.find(chunkIdx);
                        if (it == layer->SplatTiles.end()) continue;
                        const auto& sTile = it->second;
                        if (p >= sTile.Mask.size() || sTile.Mask[p] == 0u ||
                            (p * 8u + 7u) >= sTile.TargetWeights8.size()) {
                            continue;
                        }
                        const float w = (static_cast<float>(sTile.Mask[p]) / 255.0f) *
                                        std::clamp(layer->Opacity, 0.0f, 1.0f);
                        for (std::uint32_t c = 0u; c < 8u; ++c) {
                            const float target = static_cast<float>(sTile.TargetWeights8[p * 8u + c]) / 255.0f;
                            fw[c] += (target - fw[c]) * w;
                        }
                        pixelChanged = true;
                    }
                    if (pixelChanged) {
                        const auto q = QuantizeSplatSum255(fw, activeTexLayers);
                        std::memcpy(dstChunk.Splat0RGBA.data() + rgbaOff, q.data(), 4u);
                        std::memcpy(dstChunk.Splat1RGBA.data() + rgbaOff, q.data() + 4u, 4u);
                    }
                }
            }
            dstChunk.DirtyFlags |= (0x4u | (0x4u << 3u));
            terrain.SplatsDirty = true;
        }
    }
}

void TerrainLayerStack::RecompositeAll(NativeTerrain& terrain) const {
    const std::uint32_t totalChunks = terrain.ChunkCount();
    std::vector<std::uint32_t> all(totalChunks);
    for (std::uint32_t i = 0u; i < totalChunks; ++i) {
        all[i] = i;
    }
    RecompositeChunks(terrain, all);
}

std::uint32_t TerrainLayerStackSnapshot::EstimatedBytes() const noexcept {
    std::size_t total = sizeof(*this) +
                        Stack.BaseHeights.size() * sizeof(float) +
                        ErosionFlowMask.size() +
                        ErosionDepositionMask.size();
    for (const auto& s : Stack.BaseSplat0) total += s.size();
    for (const auto& s : Stack.BaseSplat1) total += s.size();
    for (const auto& l : Stack.EditLayers) {
        total += l.Name.size() + sizeof(l);
        for (const auto& [_, ht] : l.HeightTiles) {
            total += ht.Values.size() * sizeof(float) + ht.Masks.size();
        }
        for (const auto& [_, st] : l.SplatTiles) {
            total += st.TargetWeights8.size() + st.Mask.size();
        }
    }
    return static_cast<std::uint32_t>(std::min<std::size_t>(total, 0x7FFFFFFFull));
}

std::uint32_t TerrainErosionUndoPair::EstimatedBytes() const noexcept {
    return Before.EstimatedBytes() + After.EstimatedBytes();
}

} // namespace KiteTerrain
