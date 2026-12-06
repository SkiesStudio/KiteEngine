#include <KiteTerrainEditor/TerrainAutoSplat.hpp>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>

#if defined(_WIN32)
#define KITE_TERRAIN_IMPORT extern "C" __declspec(dllimport)
#else
#define KITE_TERRAIN_IMPORT extern "C"
#endif

KITE_TERRAIN_IMPORT bool kite_terrain_get_dimensions(const void*, std::uint32_t*, std::uint32_t*, std::uint32_t*,
                                                     std::uint32_t*, std::uint32_t*, float*, float*) noexcept;
KITE_TERRAIN_IMPORT bool kite_terrain_get_height(const void*, std::uint32_t, std::uint32_t, float*) noexcept;
KITE_TERRAIN_IMPORT bool kite_terrain_get_splat_pixel(const void*, std::uint32_t, std::uint32_t, std::uint32_t, std::uint8_t*) noexcept;
KITE_TERRAIN_IMPORT bool kite_terrain_set_splat_pixel(void*, std::uint32_t, std::uint32_t, std::uint32_t, const std::uint8_t*) noexcept;
KITE_TERRAIN_IMPORT bool kite_terrain_get_layer_rules(const void*, std::uint32_t, float*, float*, float*, float*) noexcept;
KITE_TERRAIN_IMPORT bool kite_terrain_commit_bounds(void*, const float*, const float*, std::uint32_t) noexcept;
KITE_TERRAIN_IMPORT std::uint32_t kite_terrain_get_erosion_masks(const void*, std::uint8_t*, std::uint8_t*, std::uint32_t) noexcept;
KITE_TERRAIN_IMPORT std::uint32_t kite_terrain_layer_get_active(const void*) noexcept;
KITE_TERRAIN_IMPORT void kite_terrain_begin_edit_batch(void*) noexcept;
KITE_TERRAIN_IMPORT bool kite_terrain_end_edit_batch(void*) noexcept;
KITE_TERRAIN_IMPORT bool kite_terrain_get_layer_splat_raw(const void*, std::uint32_t, std::uint32_t, std::uint32_t,
                                                           std::uint32_t, std::uint8_t*, std::uint8_t*) noexcept;

namespace KiteTerrainEditor {

namespace {

struct LayerRule {
    float SlopeMinDeg = 0.0f;
    float SlopeMaxDeg = 90.0f;
    float HeightMin = -10000.0f;
    float HeightMax = 10000.0f;
};

float SmoothRangeScore(float val, float minVal, float maxVal, float softMargin) noexcept {
    if (maxVal <= minVal) {
        return (std::abs(val - minVal) <= softMargin) ? 1.0f : 0.0f;
    }
    const float m = std::max(0.01f, softMargin);
    const float lo = std::clamp((val - (minVal - m)) / m, 0.0f, 1.0f);
    const float hi = std::clamp(((maxVal + m) - val) / m, 0.0f, 1.0f);
    return lo * hi;
}

std::array<std::uint8_t, 8> QuantizeWeightsSum255(const std::array<float, 8>& scores, std::uint32_t count) noexcept {
    const std::uint32_t n = std::clamp(count, 1u, 8u);
    float sum = 0.0f;
    for (std::uint32_t i = 0u; i < n; ++i) {
        sum += std::max(0.0f, scores[i]);
    }
    std::array<std::uint8_t, 8> out{};
    if (sum <= 1e-6f) {
        out[0] = 255u;
        return out;
    }
    std::array<float, 8> frac{};
    int total = 0;
    for (std::uint32_t i = 0u; i < n; ++i) {
        const float scaled = (std::max(0.0f, scores[i]) / sum) * 255.0f;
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

bool TerrainAutoSplat::GenerateFromHeightAndSlope(void* terrainComp, TerrainStrokeDelta& outDelta) {
    std::uint32_t width = 0u, depth = 0u, chunkSize = 33u, splatRes = 32u, layerCount = 1u;
    float spacing = 1.0f, elevation = 0.0f;
    if (!kite_terrain_get_dimensions(
            terrainComp, &width, &depth, &chunkSize, &splatRes, &layerCount, &spacing, &elevation) ||
        width < 2u || depth < 2u || splatRes == 0u || spacing <= 1e-5f) {
        return false;
    }

    const std::uint32_t activeLayers = std::clamp(layerCount, 1u, 8u);
    std::array<LayerRule, 8> rules{};
    for (std::uint32_t i = 0u; i < activeLayers; ++i) {
        (void)kite_terrain_get_layer_rules(
            terrainComp, i,
            &rules[i].SlopeMinDeg, &rules[i].SlopeMaxDeg,
            &rules[i].HeightMin, &rules[i].HeightMax);
    }

    auto readH = [&](std::uint32_t x, std::uint32_t z) -> float {
        float h = 0.0f;
        (void)kite_terrain_get_height(
            terrainComp, std::min(x, width - 1u), std::min(z, depth - 1u), &h);
        return h;
    };

    const std::uint32_t vertCount = width * depth;
    std::vector<std::uint8_t> flowMask;
    std::vector<std::uint8_t> depositMask;
    bool hasErosionMasks = false;
    if (kite_terrain_get_erosion_masks(terrainComp, nullptr, nullptr, 0u) == vertCount && vertCount > 0u) {
        flowMask.resize(vertCount);
        depositMask.resize(vertCount);
        hasErosionMasks = (kite_terrain_get_erosion_masks(
            terrainComp, flowMask.data(), depositMask.data(), vertCount) == vertCount);
    }
    auto sampleMaskBilinear = [&](const std::vector<std::uint8_t>& mask, std::uint32_t x0, std::uint32_t z0, float tx, float tz) -> float {
        const float m00 = static_cast<float>(mask[static_cast<std::size_t>(z0) * width + x0]) / 255.0f;
        const float m10 = static_cast<float>(mask[static_cast<std::size_t>(z0) * width + (x0 + 1u)]) / 255.0f;
        const float m01 = static_cast<float>(mask[static_cast<std::size_t>(z0 + 1u) * width + x0]) / 255.0f;
        const float m11 = static_cast<float>(mask[static_cast<std::size_t>(z0 + 1u) * width + (x0 + 1u)]) / 255.0f;
        return (m00 + (m10 - m00) * tx) * (1.0f - tz) + (m01 + (m11 - m01) * tx) * tz;
    };

    const std::uint32_t step = (chunkSize > 1u) ? (chunkSize - 1u) : 1u;
    const std::uint32_t cxCount = (width - 2u) / step + 1u;
    const std::uint32_t czCount = (depth - 2u) / step + 1u;
    bool modified = false;
    if (!outDelta.HasTargetLayer) {
        outDelta.TargetLayerId = kite_terrain_layer_get_active(terrainComp);
        outDelta.HasTargetLayer = true;
    }
    const std::uint32_t targetLayerId = outDelta.TargetLayerId;
    kite_terrain_begin_edit_batch(terrainComp);

    for (std::uint32_t cz = 0u; cz < czCount; ++cz) {
        const std::uint32_t startZ = cz * step;
        const std::uint32_t endZ = std::min(startZ + step, depth - 1u);
        for (std::uint32_t cx = 0u; cx < cxCount; ++cx) {
            const std::uint32_t startX = cx * step;
            const std::uint32_t endX = std::min(startX + step, width - 1u);
            const std::uint32_t chunkIdx = cz * cxCount + cx;

            for (std::uint32_t py = 0u; py < splatRes; ++py) {
                const float v = (splatRes > 1u) ? (static_cast<float>(py) / static_cast<float>(splatRes - 1u)) : 0.0f;
                const float gzF = static_cast<float>(startZ) + v * static_cast<float>(std::max(1u, endZ - startZ));
                const std::uint32_t z0 = std::min(static_cast<std::uint32_t>(std::floor(gzF)), depth - 2u);
                const float tz = std::clamp(gzF - static_cast<float>(z0), 0.0f, 1.0f);

                for (std::uint32_t px = 0u; px < splatRes; ++px) {
                    const float u = (splatRes > 1u) ? (static_cast<float>(px) / static_cast<float>(splatRes - 1u)) : 0.0f;
                    const float gxF = static_cast<float>(startX) + u * static_cast<float>(std::max(1u, endX - startX));
                    const std::uint32_t x0 = std::min(static_cast<std::uint32_t>(std::floor(gxF)), width - 2u);
                    const float tx = std::clamp(gxF - static_cast<float>(x0), 0.0f, 1.0f);

                    const float h00 = readH(x0, z0);
                    const float h10 = readH(x0 + 1u, z0);
                    const float h01 = readH(x0, z0 + 1u);
                    const float h11 = readH(x0 + 1u, z0 + 1u);
                    const float localH = elevation +
                        (h00 + (h10 - h00) * tx) * (1.0f - tz) +
                        (h01 + (h11 - h01) * tx) * tz;

                    const float dhdx = ((h10 - h00) * (1.0f - tz) + (h11 - h01) * tz) / spacing;
                    const float dhdz = ((h01 - h00) * (1.0f - tx) + (h11 - h10) * tx) / spacing;
                    const float slopeMag = std::hypot(dhdx, dhdz);
                    const float slopeDeg = std::atan(slopeMag) * (180.0f / 3.14159265359f);

                    std::array<float, 8> scores{};
                    for (std::uint32_t l = 0u; l < activeLayers; ++l) {
                        const float sScore = SmoothRangeScore(slopeDeg, rules[l].SlopeMinDeg, rules[l].SlopeMaxDeg, 5.0f);
                        const float hScore = SmoothRangeScore(localH, rules[l].HeightMin, rules[l].HeightMax, 2.0f);
                        scores[l] = sScore * hScore;
                    }
                    if (hasErosionMasks && activeLayers >= 2u) {
                        const float flow = sampleMaskBilinear(flowMask, x0, z0, tx, tz);
                        const float deposit = sampleMaskBilinear(depositMask, x0, z0, tx, tz);
                        if (activeLayers >= 3u) {
                            scores[2] = std::max(scores[2], flow * 0.85f) + flow * 1.25f;
                        } else {
                            scores[1] = std::max(scores[1], flow * 0.85f) + flow * 1.25f;
                        }
                        if (activeLayers >= 4u) {
                            scores[3] = std::max(scores[3], deposit * 0.85f) + deposit * 1.25f;
                        }
                    }

                    std::uint8_t oldU8[8]{};
                    if (!kite_terrain_get_splat_pixel(terrainComp, chunkIdx, px, py, oldU8)) continue;
                    const auto nextU8 = QuantizeWeightsSum255(scores, activeLayers);
                    if (std::memcmp(oldU8, nextU8.data(), 8u) != 0) {
                        std::uint8_t oldRawW[8]{};
                        std::uint8_t oldRawMask = 255u;
                        (void)kite_terrain_get_layer_splat_raw(
                            terrainComp, targetLayerId, chunkIdx, px, py, oldRawW, &oldRawMask);
                        kite_terrain_set_splat_pixel(terrainComp, chunkIdx, px, py, nextU8.data());
                        std::uint8_t newRawW[8]{};
                        std::uint8_t newRawMask = 255u;
                        (void)kite_terrain_get_layer_splat_raw(
                            terrainComp, targetLayerId, chunkIdx, px, py, newRawW, &newRawMask);
                        outDelta.RecordSplat(chunkIdx, px, py, oldRawW, newRawW, oldRawMask, newRawMask);
                        outDelta.ExpandBounds(
                            gxF * spacing, localH - 1.0f, gzF * spacing,
                            gxF * spacing + spacing, localH + 1.0f, gzF * spacing + spacing);
                        modified = true;
                    }
                }
            }
        }
    }
    (void)kite_terrain_end_edit_batch(terrainComp);

    if (modified) {
        outDelta.FinalizeCompact();
        kite_terrain_commit_bounds(terrainComp, outDelta.BoundsMin, outDelta.BoundsMax, 0x4u);
    }
    return modified;
}

} // namespace KiteTerrainEditor
