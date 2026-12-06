#include <KiteTerrain/TerrainQuery.hpp>
#include <KiteTerrain/TerrainStreamPager.hpp>
#include <KiteTerrain/TerrainWorldGrid.hpp>
#include <algorithm>
#include <array>
#include <cmath>
#include <vector>

namespace KiteTerrain {

namespace {

void NormalizeQuatWxyz(const float qIn[4], float qOut[4]) noexcept {
    const float lenSq = qIn[0] * qIn[0] + qIn[1] * qIn[1] + qIn[2] * qIn[2] + qIn[3] * qIn[3];
    if (lenSq <= 1e-12f) {
        qOut[0] = 1.0f;
        qOut[1] = qOut[2] = qOut[3] = 0.0f;
        return;
    }
    const float inv = 1.0f / std::sqrt(lenSq);
    qOut[0] = qIn[0] * inv;
    qOut[1] = qIn[1] * inv;
    qOut[2] = qIn[2] * inv;
    qOut[3] = qIn[3] * inv;
}

void RotateVecByQuat(const float q[4], const float v[3], float out[3]) noexcept {
    const float cross[3]{
        2.0f * (q[2] * v[2] - q[3] * v[1]),
        2.0f * (q[3] * v[0] - q[1] * v[2]),
        2.0f * (q[1] * v[1] - q[2] * v[0]),
    };
    out[0] = v[0] + q[0] * cross[0] + q[2] * cross[2] - q[3] * cross[1];
    out[1] = v[1] + q[0] * cross[1] + q[3] * cross[0] - q[1] * cross[2];
    out[2] = v[2] + q[0] * cross[2] + q[1] * cross[1] - q[2] * cross[0];
}

void TransformLocalToWorld(const Kite::SDK::Transform& t, const float localPt[3], float worldOut[3]) noexcept {
    float q[4];
    NormalizeQuatWxyz(t.Rotation, q);
    const float scaled[3]{localPt[0] * t.Scale[0], localPt[1] * t.Scale[1], localPt[2] * t.Scale[2]};
    float rot[3];
    RotateVecByQuat(q, scaled, rot);
    worldOut[0] = t.Position[0] + rot[0];
    worldOut[1] = t.Position[1] + rot[1];
    worldOut[2] = t.Position[2] + rot[2];
}

void WorldToLocalVec(const Kite::SDK::Transform& t, const float worldVec[3], float localOut[3]) noexcept {
    float q[4];
    NormalizeQuatWxyz(t.Rotation, q);
    const float qConj[4]{q[0], -q[1], -q[2], -q[3]};
    float unrot[3];
    RotateVecByQuat(qConj, worldVec, unrot);
    localOut[0] = (std::abs(t.Scale[0]) > 1e-6f) ? (unrot[0] / t.Scale[0]) : unrot[0];
    localOut[1] = (std::abs(t.Scale[1]) > 1e-6f) ? (unrot[1] / t.Scale[1]) : unrot[1];
    localOut[2] = (std::abs(t.Scale[2]) > 1e-6f) ? (unrot[2] / t.Scale[2]) : unrot[2];
}

void SampleRawSplatBuffersBilinear(const std::vector<std::uint8_t>& splat0,
                                     const std::vector<std::uint8_t>& splat1,
                                     std::uint32_t res,
                                     float u,
                                     float v,
                                     std::array<float, 8>& outWeights) noexcept {
    outWeights.fill(0.0f);
    outWeights[0] = 1.0f;
    if (res == 0u) return;
    const std::size_t expected = static_cast<std::size_t>(res) * res * 4u;
    const bool has0 = (splat0.size() == expected);
    const bool has1 = (splat1.size() == expected);
    if (!has0 && !has1) return;

    const float fx = std::clamp(u, 0.0f, 1.0f) * static_cast<float>(res > 1u ? res - 1u : 0u);
    const float fz = std::clamp(v, 0.0f, 1.0f) * static_cast<float>(res > 1u ? res - 1u : 0u);
    const std::uint32_t x0 = std::min(static_cast<std::uint32_t>(std::floor(fx)), res > 1u ? res - 1u : 0u);
    const std::uint32_t z0 = std::min(static_cast<std::uint32_t>(std::floor(fz)), res > 1u ? res - 1u : 0u);
    const std::uint32_t x1 = std::min(x0 + 1u, res - 1u);
    const std::uint32_t z1 = std::min(z0 + 1u, res - 1u);
    const float tx = fx - static_cast<float>(x0);
    const float tz = fz - static_cast<float>(z0);

    auto readBilinear = [&](const std::vector<std::uint8_t>& buf, int baseIdx) {
        const std::size_t p00 = (static_cast<std::size_t>(z0) * res + x0) * 4u;
        const std::size_t p10 = (static_cast<std::size_t>(z0) * res + x1) * 4u;
        const std::size_t p01 = (static_cast<std::size_t>(z1) * res + x0) * 4u;
        const std::size_t p11 = (static_cast<std::size_t>(z1) * res + x1) * 4u;
        for (int c = 0; c < 4; ++c) {
            const float c00 = static_cast<float>(buf[p00 + c]) / 255.0f;
            const float c10 = static_cast<float>(buf[p10 + c]) / 255.0f;
            const float c01 = static_cast<float>(buf[p01 + c]) / 255.0f;
            const float c11 = static_cast<float>(buf[p11 + c]) / 255.0f;
            const float row0 = c00 + (c10 - c00) * tx;
            const float row1 = c01 + (c11 - c01) * tx;
            outWeights[baseIdx + c] = row0 + (row1 - row0) * tz;
        }
    };

    if (has0) readBilinear(splat0, 0);
    if (has1) readBilinear(splat1, 4);
}

void FinalizeSampleLayersAndAlbedo(const NativeTerrain& terrain,
                                   const std::array<float, 8>& rawWeights,
                                   Kite::SDK::Contracts::TerrainSurfaceSampleV1& outSample) noexcept {
    const std::uint32_t activeLayers = static_cast<std::uint32_t>(
        std::min<std::size_t>(terrain.Layers.size(), 8u));
    std::array<std::pair<std::uint32_t, float>, 8> sorted{};
    for (std::uint32_t i = 0u; i < 8u; ++i) {
        sorted[i] = {i, (i < activeLayers) ? std::max(0.0f, rawWeights[i]) : 0.0f};
    }
    std::sort(sorted.begin(), sorted.begin() + activeLayers,
              [](const auto& a, const auto& b) { return a.second > b.second; });

    float weightSum = 0.0f;
    for (std::uint32_t k = 0u; k < 4u; ++k) {
        if (k < activeLayers) {
            outSample.LayerIndices[k] = sorted[k].first;
            outSample.LayerWeights[k] = sorted[k].second;
            weightSum += sorted[k].second;
        } else {
            outSample.LayerIndices[k] = 0u;
            outSample.LayerWeights[k] = 0.0f;
        }
    }
    if (weightSum > 1e-6f) {
        const float invSum = 1.0f / weightSum;
        for (float& wVal : outSample.LayerWeights) wVal *= invSum;
    } else {
        for (std::uint32_t k = 0u; k < 4u; ++k) {
            outSample.LayerIndices[k] = 0u;
            outSample.LayerWeights[k] = (k == 0u) ? 1.0f : 0.0f;
        }
    }

    const std::uint32_t domIdx = (outSample.LayerIndices[0] < terrain.Layers.size()) ? outSample.LayerIndices[0] : 0u;
    const std::string& domTagStr = terrain.Layers.empty()
        ? terrain.SurfaceTag
        : (terrain.Layers[domIdx].SurfaceTag.empty() ? terrain.SurfaceTag : terrain.Layers[domIdx].SurfaceTag);
    outSample.DominantSurfaceTagId = ComputeSurfaceTagId(domTagStr);

    std::array<float, 3> albedo{0.0f, 0.0f, 0.0f};
    if (!terrain.Layers.empty()) {
        for (std::uint32_t k = 0u; k < 4u; ++k) {
            const float kw = outSample.LayerWeights[k];
            if (kw <= 0.0f) continue;
            const std::uint32_t li = outSample.LayerIndices[k];
            if (li < terrain.Layers.size()) {
                albedo[0] += terrain.Layers[li].GroundAlbedoRGB[0] * kw;
                albedo[1] += terrain.Layers[li].GroundAlbedoRGB[1] * kw;
                albedo[2] += terrain.Layers[li].GroundAlbedoRGB[2] * kw;
            }
        }
    }
    outSample.GroundAlbedoRGB[0] = albedo[0];
    outSample.GroundAlbedoRGB[1] = albedo[1];
    outSample.GroundAlbedoRGB[2] = albedo[2];
}

void SampleChunkSplatBilinear(const TerrainChunkRuntimeState& chunk,
                              std::uint32_t res,
                              float u,
                              float v,
                              std::array<float, 8>& outWeights) noexcept {
    SampleRawSplatBuffersBilinear(chunk.Splat0RGBA, chunk.Splat1RGBA, res, u, v, outWeights);
}

} // namespace

std::uint32_t ComputeSurfaceTagId(std::string_view tagName) noexcept {
    while (!tagName.empty() &&
           (tagName.front() == ' ' || tagName.front() == '\t' || tagName.front() == '\r' || tagName.front() == '\n')) {
        tagName.remove_prefix(1);
    }
    while (!tagName.empty() &&
           (tagName.back() == ' ' || tagName.back() == '\t' || tagName.back() == '\r' || tagName.back() == '\n')) {
        tagName.remove_suffix(1);
    }
    if (tagName.empty()) {
        return 0u;
    }
    auto asciiLower = [](char c) noexcept -> unsigned char {
        return (c >= 'A' && c <= 'Z') ? static_cast<unsigned char>(c - 'A' + 'a') : static_cast<unsigned char>(c);
    };
    constexpr std::string_view kDefault = "default";
    if (tagName.size() == kDefault.size()) {
        bool isDefault = true;
        for (std::size_t i = 0; i < kDefault.size(); ++i) {
            if (static_cast<char>(asciiLower(tagName[i])) != kDefault[i]) {
                isDefault = false;
                break;
            }
        }
        if (isDefault) {
            return 0u;
        }
    }
    std::uint32_t hash = 2166136261u;
    for (char c : tagName) {
        hash ^= asciiLower(c);
        hash *= 16777619u;
    }
    return (hash == 0u) ? 1u : hash;
}

QuadLayerSample SampleQuadDominantLayer(const NativeTerrain& terrain,
                                        std::uint32_t qx,
                                        std::uint32_t qz) noexcept {
    QuadLayerSample result{};
    const std::uint32_t fallbackTag = ComputeSurfaceTagId(terrain.SurfaceTag);
    if (terrain.Layers.empty()) {
        result.SurfaceTagId = fallbackTag;
        return result;
    }
    if (terrain.Width < 2u || terrain.Depth < 2u) {
        const auto& l0 = terrain.Layers[0];
        result.SurfaceTagId = l0.SurfaceTag.empty() ? fallbackTag : ComputeSurfaceTagId(l0.SurfaceTag);
        return result;
    }

    const std::uint32_t clampedQx = std::min(qx, terrain.Width - 2u);
    const std::uint32_t clampedQz = std::min(qz, terrain.Depth - 2u);
    const std::uint32_t cxCount = terrain.ChunksX();
    const std::uint32_t czCount = terrain.ChunksZ();

    std::uint32_t bestLayer = 0u;
    if (cxCount > 0u && czCount > 0u && !terrain.Chunks.empty()) {
        const std::uint32_t step = (terrain.ChunkSize > 1u) ? (terrain.ChunkSize - 1u) : 1u;
        const std::uint32_t cx = std::min(clampedQx / step, cxCount - 1u);
        const std::uint32_t cz = std::min(clampedQz / step, czCount - 1u);
        const std::uint32_t chunkIdx = cz * cxCount + cx;
        if (chunkIdx < terrain.Chunks.size()) {
            const std::uint32_t startX = cx * step;
            const std::uint32_t startZ = cz * step;
            const std::uint32_t endX = std::min(startX + step, terrain.Width - 1u);
            const std::uint32_t endZ = std::min(startZ + step, terrain.Depth - 1u);
            const float u = (static_cast<float>(clampedQx - startX) + 0.5f) /
                            static_cast<float>(std::max(1u, endX - startX));
            const float v = (static_cast<float>(clampedQz - startZ) + 0.5f) /
                            static_cast<float>(std::max(1u, endZ - startZ));

            std::array<float, 8> w{};
            SampleChunkSplatBilinear(terrain.Chunks[chunkIdx], terrain.SplatResolutionPerChunk, u, v, w);
            const std::uint32_t activeLayers = static_cast<std::uint32_t>(
                std::min<std::size_t>(terrain.Layers.size(), 8u));
            float bestWeight = -1.0f;
            for (std::uint32_t l = 0u; l < activeLayers; ++l) {
                if (w[l] > bestWeight) {
                    bestWeight = w[l];
                    bestLayer = l;
                }
            }
        }
    }

    result.LayerIndex = bestLayer;
    const auto& layer = terrain.Layers[bestLayer];
    result.SurfaceTagId = layer.SurfaceTag.empty() ? fallbackTag : ComputeSurfaceTagId(layer.SurfaceTag);
    return result;
}

QuadLayerSample SamplePayloadQuadDominantLayer(const NativeTerrain& terrain,
                                               const StreamedChunkPayload& payload,
                                               std::uint32_t localQx,
                                               std::uint32_t localQz) noexcept {
    QuadLayerSample result{};
    const std::uint32_t fallbackTag = ComputeSurfaceTagId(terrain.SurfaceTag);
    if (terrain.Layers.empty()) {
        result.SurfaceTagId = fallbackTag;
        return result;
    }
    const std::uint32_t step = (payload.ChunkSide > 1u) ? (payload.ChunkSide - 1u) : 1u;
    const std::uint32_t startX = payload.ChunkX * step;
    const std::uint32_t startZ = payload.ChunkZ * step;
    const std::uint32_t endX = (terrain.Width > 1u) ? std::min(startX + step, terrain.Width - 1u) : (startX + step);
    const std::uint32_t endZ = (terrain.Depth > 1u) ? std::min(startZ + step, terrain.Depth - 1u) : (startZ + step);
    const std::uint32_t spanX = std::max(1u, endX - startX);
    const std::uint32_t spanZ = std::max(1u, endZ - startZ);
    const float u = (static_cast<float>(std::min(localQx, spanX - 1u)) + 0.5f) / static_cast<float>(spanX);
    const float v = (static_cast<float>(std::min(localQz, spanZ - 1u)) + 0.5f) / static_cast<float>(spanZ);

    std::array<float, 8> w{};
    const std::uint32_t res = (payload.SplatResolution > 0u) ? payload.SplatResolution : terrain.SplatResolutionPerChunk;
    SampleRawSplatBuffersBilinear(payload.Splat0RGBA, payload.Splat1RGBA, res, u, v, w);

    const std::uint32_t activeLayers = static_cast<std::uint32_t>(std::min<std::size_t>(terrain.Layers.size(), 8u));
    std::uint32_t bestLayer = 0u;
    float bestWeight = -1.0f;
    for (std::uint32_t l = 0u; l < activeLayers; ++l) {
        if (w[l] > bestWeight) {
            bestWeight = w[l];
            bestLayer = l;
        }
    }
    result.LayerIndex = bestLayer;
    const auto& layer = terrain.Layers[bestLayer];
    result.SurfaceTagId = layer.SurfaceTag.empty() ? fallbackTag : ComputeSurfaceTagId(layer.SurfaceTag);
    return result;
}

bool SampleTerrainSurfaceAtWorldXZ(const NativeTerrain& terrain,
                                   const Kite::SDK::Transform& worldTransform,
                                   float worldX,
                                   float worldZ,
                                   Kite::SDK::Contracts::TerrainSurfaceSampleV1& outSample) noexcept {
    if (!terrain.Valid() || terrain.Heights.empty() || terrain.Width < 2u || terrain.Depth < 2u) {
        return false;
    }

    const float maxLocalX = static_cast<float>(terrain.Width - 1u) * terrain.Spacing;
    const float maxLocalZ = static_cast<float>(terrain.Depth - 1u) * terrain.Spacing;

    const float relOrigin[3]{
        worldX - worldTransform.Position[0],
        0.0f,
        worldZ - worldTransform.Position[2],
    };
    float localPt[3]{};
    WorldToLocalVec(worldTransform, relOrigin, localPt);

    const bool hasTilt = (std::abs(worldTransform.Rotation[1]) + std::abs(worldTransform.Rotation[3])) > 1e-4f;
    if (hasTilt) {
        const float worldDown[3]{0.0f, -1.0f, 0.0f};
        float localDir[3]{};
        WorldToLocalVec(worldTransform, worldDown, localDir);
        if (std::abs(localDir[1]) > 1e-4f) {
            const float t = (terrain.Elevation - localPt[1]) / localDir[1];
            localPt[0] += localDir[0] * t;
            localPt[2] += localDir[2] * t;
        }
    }

    const float eps = std::max(1e-3f, terrain.Spacing * 1e-3f);
    if (localPt[0] < -eps || localPt[2] < -eps ||
        localPt[0] > maxLocalX + eps || localPt[2] > maxLocalZ + eps) {
        return false;
    }

    const float lx = std::clamp(localPt[0], 0.0f, maxLocalX);
    const float lz = std::clamp(localPt[2], 0.0f, maxLocalZ);
    const float fx = std::clamp(lx / terrain.Spacing, 0.0f, static_cast<float>(terrain.Width - 1u));
    const float fz = std::clamp(lz / terrain.Spacing, 0.0f, static_cast<float>(terrain.Depth - 1u));

    const std::uint32_t x0 = std::min(static_cast<std::uint32_t>(std::floor(fx)), terrain.Width - 2u);
    const std::uint32_t z0 = std::min(static_cast<std::uint32_t>(std::floor(fz)), terrain.Depth - 2u);
    const float tx = fx - static_cast<float>(x0);
    const float tz = fz - static_cast<float>(z0);

    const std::uint32_t w = terrain.Width;
    const float h00 = terrain.Heights[static_cast<std::size_t>(z0) * w + x0];
    const float h10 = terrain.Heights[static_cast<std::size_t>(z0) * w + (x0 + 1u)];
    const float h01 = terrain.Heights[static_cast<std::size_t>(z0 + 1u) * w + x0];
    const float h11 = terrain.Heights[static_cast<std::size_t>(z0 + 1u) * w + (x0 + 1u)];

    const float hx0 = h00 + (h10 - h00) * tx;
    const float hx1 = h01 + (h11 - h01) * tx;
    const float localH = terrain.Elevation + hx0 + (hx1 - hx0) * tz;

    const float dhdx = ((h10 - h00) * (1.0f - tz) + (h11 - h01) * tz) / terrain.Spacing;
    const float dhdz = ((h01 - h00) * (1.0f - tx) + (h11 - h10) * tx) / terrain.Spacing;
    float localN[3]{-dhdx, 1.0f, -dhdz};
    localN[0] = (std::abs(worldTransform.Scale[0]) > 1e-6f) ? (localN[0] / worldTransform.Scale[0]) : localN[0];
    localN[1] = (std::abs(worldTransform.Scale[1]) > 1e-6f) ? (localN[1] / worldTransform.Scale[1]) : localN[1];
    localN[2] = (std::abs(worldTransform.Scale[2]) > 1e-6f) ? (localN[2] / worldTransform.Scale[2]) : localN[2];

    float qNorm[4];
    NormalizeQuatWxyz(worldTransform.Rotation, qNorm);
    float worldN[3];
    RotateVecByQuat(qNorm, localN, worldN);
    const float nLenSq = worldN[0] * worldN[0] + worldN[1] * worldN[1] + worldN[2] * worldN[2];
    if (nLenSq > 1e-12f) {
        const float invN = 1.0f / std::sqrt(nLenSq);
        worldN[0] *= invN;
        worldN[1] *= invN;
        worldN[2] *= invN;
    } else {
        worldN[0] = 0.0f;
        worldN[1] = 1.0f;
        worldN[2] = 0.0f;
    }

    const float worldPos[3]{};
    float resolvedWorld[3]{};
    const float localPos[3]{lx, localH, lz};
    TransformLocalToWorld(worldTransform, localPos, resolvedWorld);

    const std::size_t qIdx = static_cast<std::size_t>(z0) * (terrain.Width - 1u) + x0;
    const bool isHole = (!terrain.HoleQuads.empty() && qIdx < terrain.HoleQuads.size() && terrain.HoleQuads[qIdx] != 0u);

    std::array<float, 8> rawWeights{};
    rawWeights.fill(0.0f);
    rawWeights[0] = 1.0f;
    const std::uint32_t cxCount = terrain.ChunksX();
    const std::uint32_t czCount = terrain.ChunksZ();
    if (cxCount > 0u && czCount > 0u && !terrain.Chunks.empty()) {
        const std::uint32_t step = (terrain.ChunkSize > 1u) ? (terrain.ChunkSize - 1u) : 1u;
        const std::uint32_t cx = std::min(x0 / step, cxCount - 1u);
        const std::uint32_t cz = std::min(z0 / step, czCount - 1u);
        const std::uint32_t chunkIdx = cz * cxCount + cx;
        if (chunkIdx < terrain.Chunks.size()) {
            const std::uint32_t startX = cx * step;
            const std::uint32_t startZ = cz * step;
            const std::uint32_t endX = std::min(startX + step, terrain.Width - 1u);
            const std::uint32_t endZ = std::min(startZ + step, terrain.Depth - 1u);
            const float u = (fx - static_cast<float>(startX)) / static_cast<float>(std::max(1u, endX - startX));
            const float v = (fz - static_cast<float>(startZ)) / static_cast<float>(std::max(1u, endZ - startZ));
            SampleChunkSplatBilinear(terrain.Chunks[chunkIdx], terrain.SplatResolutionPerChunk, u, v, rawWeights);
        }
    }

    const std::uint32_t activeLayers = static_cast<std::uint32_t>(
        std::min<std::size_t>(terrain.Layers.size(), 8u));
    std::array<std::pair<std::uint32_t, float>, 8> sorted{};
    for (std::uint32_t i = 0u; i < 8u; ++i) {
        sorted[i] = {i, (i < activeLayers) ? std::max(0.0f, rawWeights[i]) : 0.0f};
    }
    std::sort(sorted.begin(), sorted.begin() + activeLayers,
              [](const auto& a, const auto& b) { return a.second > b.second; });

    outSample.StructSize = sizeof(outSample);
    outSample.Version = Kite::SDK::Version;
    outSample.Found = 1u;
    outSample.IsHole = isHole ? 1u : 0u;
    outSample.Height = resolvedWorld[1];
    outSample.Normal[0] = worldN[0];
    outSample.Normal[1] = worldN[1];
    outSample.Normal[2] = worldN[2];

    float weightSum = 0.0f;
    for (std::uint32_t k = 0u; k < 4u; ++k) {
        if (k < activeLayers) {
            outSample.LayerIndices[k] = sorted[k].first;
            outSample.LayerWeights[k] = sorted[k].second;
            weightSum += sorted[k].second;
        } else {
            outSample.LayerIndices[k] = 0u;
            outSample.LayerWeights[k] = 0.0f;
        }
    }

    if (weightSum > 1e-6f) {
        const float invSum = 1.0f / weightSum;
        for (float& wVal : outSample.LayerWeights) {
            wVal *= invSum;
        }
    } else {
        for (std::uint32_t k = 0u; k < 4u; ++k) {
            outSample.LayerIndices[k] = 0u;
            outSample.LayerWeights[k] = (k == 0u) ? 1.0f : 0.0f;
        }
    }

    const std::uint32_t domIdx = (outSample.LayerIndices[0] < terrain.Layers.size()) ? outSample.LayerIndices[0] : 0u;
    const std::string& domTagStr = terrain.Layers.empty()
        ? terrain.SurfaceTag
        : (terrain.Layers[domIdx].SurfaceTag.empty() ? terrain.SurfaceTag : terrain.Layers[domIdx].SurfaceTag);
    outSample.DominantSurfaceTagId = ComputeSurfaceTagId(domTagStr);

    std::array<float, 3> albedo{0.0f, 0.0f, 0.0f};
    if (!terrain.Layers.empty()) {
        for (std::uint32_t k = 0u; k < 4u; ++k) {
            const float kw = outSample.LayerWeights[k];
            if (kw <= 0.0f) continue;
            const std::uint32_t li = outSample.LayerIndices[k];
            if (li < terrain.Layers.size()) {
                albedo[0] += terrain.Layers[li].GroundAlbedoRGB[0] * kw;
                albedo[1] += terrain.Layers[li].GroundAlbedoRGB[1] * kw;
                albedo[2] += terrain.Layers[li].GroundAlbedoRGB[2] * kw;
            }
        }
    }
    outSample.GroundAlbedoRGB[0] = albedo[0];
    outSample.GroundAlbedoRGB[1] = albedo[1];
    outSample.GroundAlbedoRGB[2] = albedo[2];
    (void)worldPos;
    return true;
}

bool SampleTerrainSurfaceAtWorldXZWithFallback(const NativeTerrain& terrain,
                                               const Kite::SDK::Transform& worldTransform,
                                               const double* worldOriginD,
                                               double worldX,
                                               double worldZ,
                                               const TerrainStreamPager* pager,
                                               const TerrainWorldGrid* grid,
                                               Kite::SDK::Contracts::TerrainSurfaceSampleV1& outSample) noexcept {
    if (!terrain.Heights.empty()) {
        const double ox = worldOriginD ? worldOriginD[0] : static_cast<double>(worldTransform.Position[0]);
        const double oz = worldOriginD ? worldOriginD[2] : static_cast<double>(worldTransform.Position[2]);
        Kite::SDK::Transform shifted = worldTransform;
        const float relX = static_cast<float>(worldX - ox);
        const float relZ = static_cast<float>(worldZ - oz);
        shifted.Position[0] = 0.0f;
        shifted.Position[2] = 0.0f;
        if (SampleTerrainSurfaceAtWorldXZ(terrain, shifted, relX, relZ, outSample)) {
            outSample.Height += worldTransform.Position[1] - shifted.Position[1];
            return true;
        }
    }

    if (terrain.Valid() && terrain.Width >= 2u && terrain.Depth >= 2u && pager && pager->IsInitialized()) {
        const double ox = worldOriginD ? worldOriginD[0] : static_cast<double>(worldTransform.Position[0]);
        const double oz = worldOriginD ? worldOriginD[2] : static_cast<double>(worldTransform.Position[2]);
        const float maxLocalX = static_cast<float>(terrain.Width - 1u) * terrain.Spacing;
        const float maxLocalZ = static_cast<float>(terrain.Depth - 1u) * terrain.Spacing;
        const float relOrigin[3]{static_cast<float>(worldX - ox), 0.0f, static_cast<float>(worldZ - oz)};
        float localPt[3]{};
        WorldToLocalVec(worldTransform, relOrigin, localPt);

        const float eps = std::max(1e-3f, terrain.Spacing * 1e-3f);
        if (localPt[0] >= -eps && localPt[2] >= -eps &&
            localPt[0] <= maxLocalX + eps && localPt[2] <= maxLocalZ + eps) {
            const float lxWorld = std::clamp(localPt[0], 0.0f, maxLocalX);
            const float lzWorld = std::clamp(localPt[2], 0.0f, maxLocalZ);
            const float fx = std::clamp(lxWorld / terrain.Spacing, 0.0f, static_cast<float>(terrain.Width - 1u));
            const float fz = std::clamp(lzWorld / terrain.Spacing, 0.0f, static_cast<float>(terrain.Depth - 1u));
            const std::uint32_t gx0 = std::min(static_cast<std::uint32_t>(std::floor(fx)), terrain.Width - 2u);
            const std::uint32_t gz0 = std::min(static_cast<std::uint32_t>(std::floor(fz)), terrain.Depth - 2u);
            const std::uint32_t step = (terrain.ChunkSize > 1u) ? (terrain.ChunkSize - 1u) : 1u;
            const std::uint32_t cx = std::min(gx0 / step, terrain.ChunksX() - 1u);
            const std::uint32_t cz = std::min(gz0 / step, terrain.ChunksZ() - 1u);
            const std::uint32_t chunkIdx = cz * terrain.ChunksX() + cx;

            if (const auto* slot = pager->GetChunkSlot(chunkIdx);
                slot && slot->State == ChunkResidencyState::Resident && !slot->Payload.LocalHeights.empty()) {
                const auto& p = slot->Payload;
                const std::uint32_t side = p.ChunkSide;
                const std::uint32_t startX = cx * step;
                const std::uint32_t startZ = cz * step;
                const std::uint32_t endX = std::min(startX + step, terrain.Width - 1u);
                const std::uint32_t endZ = std::min(startZ + step, terrain.Depth - 1u);
                const std::uint32_t lx0 = std::min(gx0 - startX, side - 2u);
                const std::uint32_t lz0 = std::min(gz0 - startZ, side - 2u);
                const float tx = std::clamp(fx - static_cast<float>(gx0), 0.0f, 1.0f);
                const float tz = std::clamp(fz - static_cast<float>(gz0), 0.0f, 1.0f);

                const float h00 = p.LocalHeights[static_cast<std::size_t>(lz0) * side + lx0];
                const float h10 = p.LocalHeights[static_cast<std::size_t>(lz0) * side + (lx0 + 1u)];
                const float h01 = p.LocalHeights[static_cast<std::size_t>(lz0 + 1u) * side + lx0];
                const float h11 = p.LocalHeights[static_cast<std::size_t>(lz0 + 1u) * side + (lx0 + 1u)];
                const float hx0 = h00 + (h10 - h00) * tx;
                const float hx1 = h01 + (h11 - h01) * tx;
                const float localH = terrain.Elevation + hx0 + (hx1 - hx0) * tz;

                const float dhdx = ((h10 - h00) * (1.0f - tz) + (h11 - h01) * tz) / terrain.Spacing;
                const float dhdz = ((h01 - h00) * (1.0f - tx) + (h11 - h10) * tx) / terrain.Spacing;
                float localN[3]{-dhdx, 1.0f, -dhdz};
                localN[0] = (std::abs(worldTransform.Scale[0]) > 1e-6f) ? (localN[0] / worldTransform.Scale[0]) : localN[0];
                localN[1] = (std::abs(worldTransform.Scale[1]) > 1e-6f) ? (localN[1] / worldTransform.Scale[1]) : localN[1];
                localN[2] = (std::abs(worldTransform.Scale[2]) > 1e-6f) ? (localN[2] / worldTransform.Scale[2]) : localN[2];
                float qNorm[4], worldN[3];
                NormalizeQuatWxyz(worldTransform.Rotation, qNorm);
                RotateVecByQuat(qNorm, localN, worldN);
                const float nLenSq = worldN[0] * worldN[0] + worldN[1] * worldN[1] + worldN[2] * worldN[2];
                if (nLenSq > 1e-12f) {
                    const float invN = 1.0f / std::sqrt(nLenSq);
                    worldN[0] *= invN; worldN[1] *= invN; worldN[2] *= invN;
                } else {
                    worldN[0] = 0.0f; worldN[1] = 1.0f; worldN[2] = 0.0f;
                }

                float resolvedWorld[3]{};
                const float localPos[3]{lxWorld, localH, lzWorld};
                TransformLocalToWorld(worldTransform, localPos, resolvedWorld);

                const std::uint32_t qSide = side - 1u;
                const std::size_t qIdx = static_cast<std::size_t>(lz0) * qSide + lx0;
                const bool isHole = (qIdx < p.LocalHoles.size() && p.LocalHoles[qIdx] != 0u);

                const float u = (fx - static_cast<float>(startX)) / static_cast<float>(std::max(1u, endX - startX));
                const float v = (fz - static_cast<float>(startZ)) / static_cast<float>(std::max(1u, endZ - startZ));
                std::array<float, 8> rawWeights{};
                const std::uint32_t res = (p.SplatResolution > 0u) ? p.SplatResolution : terrain.SplatResolutionPerChunk;
                SampleRawSplatBuffersBilinear(p.Splat0RGBA, p.Splat1RGBA, res, u, v, rawWeights);

                outSample = {};
                outSample.StructSize = sizeof(outSample);
                outSample.Version = Kite::SDK::Version;
                outSample.Found = 1u;
                outSample.IsHole = isHole ? 1u : 0u;
                outSample.Height = resolvedWorld[1];
                outSample.Normal[0] = worldN[0];
                outSample.Normal[1] = worldN[1];
                outSample.Normal[2] = worldN[2];
                FinalizeSampleLayersAndAlbedo(terrain, rawWeights, outSample);
                return true;
            }
        }
    }

    if (grid && grid->GetConfig().Procedural.Enabled) {
        float h = 0.0f;
        float n[3]{0.0f, 1.0f, 0.0f};
        std::uint8_t splat8[8]{};
        if (grid->SampleWorldD(worldX, worldZ, nullptr, nullptr, h, n, splat8)) {
            std::array<float, 8> rawWeights{};
            for (int i = 0; i < 8; ++i) rawWeights[i] = static_cast<float>(splat8[i]) / 255.0f;
            outSample = {};
            outSample.StructSize = sizeof(outSample);
            outSample.Version = Kite::SDK::Version;
            outSample.Found = 1u;
            outSample.IsHole = 0u;
            outSample.Height = worldTransform.Position[1] + h;
            outSample.Normal[0] = n[0];
            outSample.Normal[1] = n[1];
            outSample.Normal[2] = n[2];
            FinalizeSampleLayersAndAlbedo(terrain, rawWeights, outSample);
            return true;
        }
    }
    return false;
}

} // namespace KiteTerrain
