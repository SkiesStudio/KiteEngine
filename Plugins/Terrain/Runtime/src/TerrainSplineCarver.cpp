#include <KiteTerrain/TerrainSplineCarver.hpp>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <unordered_set>
#include <vector>

namespace KiteTerrain {

namespace {

void TransformPoint(const Kite::SDK::Transform& t, const float* point, float* out) noexcept {
    const float v[]{point[0] * t.Scale[0], point[1] * t.Scale[1], point[2] * t.Scale[2]};
    const auto* q = t.Rotation;
    const float cross[]{
        2.0f * (q[2] * v[2] - q[3] * v[1]),
        2.0f * (q[3] * v[0] - q[1] * v[2]),
        2.0f * (q[1] * v[1] - q[2] * v[0])
    };
    out[0] = t.Position[0] + v[0] + q[0] * cross[0] + q[2] * cross[2] - q[3] * cross[1];
    out[1] = t.Position[1] + v[1] + q[0] * cross[1] + q[3] * cross[0] - q[1] * cross[2];
    out[2] = t.Position[2] + v[2] + q[0] * cross[2] + q[1] * cross[1] - q[2] * cross[0];
}

void ExpandBounds3(float min3[3], float max3[3],
                   float minX, float minY, float minZ,
                   float maxX, float maxY, float maxZ) noexcept {
    min3[0] = std::min(min3[0], minX);
    min3[1] = std::min(min3[1], minY);
    min3[2] = std::min(min3[2], minZ);
    max3[0] = std::max(max3[0], maxX);
    max3[1] = std::max(max3[1], maxY);
    max3[2] = std::max(max3[2], maxZ);
}

std::array<std::uint8_t, 8> QuantizeRoadBlendSum255(const std::array<float, 8>& weights, std::uint32_t activeLayers) noexcept {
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

bool PopulateSplineLayerTiles(const Kite::SDK::RuntimeServices* services,
                              const Kite::SDK::Contracts::SplineCurveInterfaceV1* splineApi,
                              std::uint64_t owner,
                              NativeTerrain& terrain,
                              std::uint64_t targetSpline,
                              TerrainEditLayer& layer,
                              float outLocalMin3[3],
                              float outLocalMax3[3],
                              std::uint32_t& outModMask) {
    outModMask = 0u;
    outLocalMin3[0] = outLocalMin3[1] = outLocalMin3[2] = std::numeric_limits<float>::max();
    outLocalMax3[0] = outLocalMax3[1] = outLocalMax3[2] = std::numeric_limits<float>::lowest();

    layer.HeightTiles.clear();
    layer.SplatTiles.clear();

    float totalLength = 0.0f;
    if (!splineApi || !splineApi->GetTotalLength || !splineApi->SampleAtDistance ||
        !splineApi->GetTotalLength(splineApi->User, terrain.SceneId, targetSpline, &totalLength) ||
        totalLength <= 1e-4f) {
        return false;
    }

    const float stepDist = std::clamp(terrain.Spacing * 0.5f, 0.25f, 0.75f);
    const std::uint32_t numSamples = std::clamp(
        static_cast<std::uint32_t>(std::ceil(totalLength / stepDist)) + 1u, 2u, 4096u);
    std::vector<Kite::SDK::Contracts::SplineSampleV1> samples;
    samples.reserve(numSamples);

    float maxHalfWidth = 0.0f;
    float curveMinX = std::numeric_limits<float>::max();
    float curveMaxX = std::numeric_limits<float>::lowest();
    float curveMinZ = std::numeric_limits<float>::max();
    float curveMaxZ = std::numeric_limits<float>::lowest();

    for (std::uint32_t i = 0u; i < numSamples; ++i) {
        const float d = (i + 1u == numSamples)
            ? totalLength
            : (static_cast<float>(i) / static_cast<float>(numSamples - 1u)) * totalLength;
        Kite::SDK::Contracts::SplineSampleV1 s{};
        s.StructSize = sizeof(s);
        s.Version = Kite::SDK::Version;
        if (splineApi->SampleAtDistance(splineApi->User, terrain.SceneId, targetSpline, d, &s) && s.Valid != 0u) {
            samples.push_back(s);
            const float hw = std::max(0.25f, s.Width * 0.5f);
            maxHalfWidth = std::max(maxHalfWidth, hw);
            curveMinX = std::min(curveMinX, s.Position[0]);
            curveMaxX = std::max(curveMaxX, s.Position[0]);
            curveMinZ = std::min(curveMinZ, s.Position[2]);
            curveMaxZ = std::max(curveMaxZ, s.Position[2]);
        }
    }
    if (samples.empty()) return false;

    const float embank = std::max(0.0f, layer.CarveEmbankmentWidth);
    const float reach = maxHalfWidth + embank;
    curveMinX -= reach;
    curveMaxX += reach;
    curveMinZ -= reach;
    curveMaxZ += reach;

    Kite::SDK::Transform xf{{0.0f, 0.0f, 0.0f}, {1.0f, 0.0f, 0.0f, 0.0f}, {1.0f, 1.0f, 1.0f}};
    if (services && services->GetTransform && terrain.EntityId != 0u) {
        (void)services->GetTransform(services->User, owner, {terrain.SceneId, terrain.EntityId}, &xf);
    }
    const float invScaleY = (std::abs(xf.Scale[1]) > 1e-6f) ? (1.0f / xf.Scale[1]) : 1.0f;

    auto findClosestSample = [&](float wx, float wz,
                                 const Kite::SDK::Contracts::SplineSampleV1*& outSample,
                                 float& outDistXZ,
                                 float& outSignedLat) {
        float bestDistSq = std::numeric_limits<float>::max();
        const Kite::SDK::Contracts::SplineSampleV1* bestPtr = nullptr;
        for (const auto& s : samples) {
            const float dx = wx - s.Position[0];
            const float dz = wz - s.Position[2];
            const float dSq = dx * dx + dz * dz;
            if (dSq < bestDistSq) {
                bestDistSq = dSq;
                bestPtr = &s;
            }
        }
        outSample = bestPtr;
        if (!bestPtr) {
            outDistXZ = std::numeric_limits<float>::max();
            outSignedLat = 0.0f;
            return;
        }
        outDistXZ = std::sqrt(bestDistSq);
        const float rx = bestPtr->Right[0];
        const float rz = bestPtr->Right[2];
        const float rLen = std::hypot(rx, rz);
        if (rLen > 1e-5f) {
            outSignedLat = ((wx - bestPtr->Position[0]) * rx + (wz - bestPtr->Position[2]) * rz) / rLen;
        } else {
            outSignedLat = outDistXZ;
        }
    };

    bool anyWritten = false;
    const auto& baseHeights = (terrain.LayerStack.Initialized &&
                               terrain.LayerStack.BaseHeights.size() == terrain.Heights.size())
        ? terrain.LayerStack.BaseHeights
        : terrain.Heights;

    for (std::uint32_t z = 0u; z < terrain.Depth; ++z) {
        const float lz = static_cast<float>(z) * terrain.Spacing;
        for (std::uint32_t x = 0u; x < terrain.Width; ++x) {
            const float lx = static_cast<float>(x) * terrain.Spacing;
            const std::size_t idx = static_cast<std::size_t>(z) * terrain.Width + x;
            const float baseH = baseHeights[idx];
            const float localPt[3]{lx, terrain.Elevation + baseH, lz};
            float worldPt[3]{};
            TransformPoint(xf, localPt, worldPt);

            if (worldPt[0] < curveMinX || worldPt[0] > curveMaxX ||
                worldPt[2] < curveMinZ || worldPt[2] > curveMaxZ) {
                continue;
            }

            const Kite::SDK::Contracts::SplineSampleV1* bestSample = nullptr;
            float distXZ = 0.0f;
            float signedLat = 0.0f;
            findClosestSample(worldPt[0], worldPt[2], bestSample, distXZ, signedLat);
            if (!bestSample) continue;

            const float halfRoad = std::max(0.25f, bestSample->Width * 0.5f);
            const float outerR = halfRoad + embank;
            if (distXZ > outerR) continue;

            float blend = 1.0f;
            if (distXZ > halfRoad) {
                if (embank <= 1e-4f) continue;
                const float t = std::clamp((distXZ - halfRoad) / embank, 0.0f, 1.0f);
                blend = 0.5f * (1.0f + std::cos(t * 3.14159265359f));
            }
            const std::uint8_t maskU8 = static_cast<std::uint8_t>(std::clamp(std::llround(blend * 255.0f), 0ll, 255ll));
            if (maskU8 == 0u) continue;

            const float bankOffset = std::clamp(signedLat, -halfRoad, halfRoad) * bestSample->Right[1];
            const float targetWorldY = bestSample->Position[1] + layer.CarveHeightOffset + bankOffset;
            const float targetLocalH = (targetWorldY - xf.Position[1]) * invScaleY - terrain.Elevation;

            if (terrain.LayerStack.WriteHeightDelta(terrain, layer.LayerId, x, z, targetLocalH, maskU8)) {
                outModMask |= 0x3u;
                ExpandBounds3(outLocalMin3, outLocalMax3,
                              lx - terrain.Spacing, terrain.Elevation + std::min(baseH, targetLocalH), lz - terrain.Spacing,
                              lx + terrain.Spacing, terrain.Elevation + std::max(baseH, targetLocalH), lz + terrain.Spacing);
                anyWritten = true;
            }
        }
    }

    if (layer.CarveRoadLayerIndex >= 0 &&
        static_cast<std::uint32_t>(layer.CarveRoadLayerIndex) < terrain.Layers.size()) {
        terrain.LayerStack.EnsureBaseSplatsCaptured(terrain);
        const std::uint32_t activeLayers = static_cast<std::uint32_t>(
            std::min<std::size_t>(terrain.Layers.size(), 8u));
        const std::uint32_t roadLayer = static_cast<std::uint32_t>(layer.CarveRoadLayerIndex);
        const std::uint32_t step = (terrain.ChunkSize > 1u) ? (terrain.ChunkSize - 1u) : 1u;
        const std::uint32_t cxCount = terrain.ChunksX();
        const std::uint32_t czCount = terrain.ChunksZ();
        const std::uint32_t res = terrain.SplatResolutionPerChunk;

        std::array<float, 8> fw{};
        fw[roadLayer] = 1.0f;
        const auto roadWeights = QuantizeRoadBlendSum255(fw, activeLayers);

        for (std::uint32_t cz = 0u; cz < czCount; ++cz) {
            const float cMinZ = static_cast<float>(cz * step) * terrain.Spacing;
            const std::uint32_t endZ = std::min((cz + 1u) * step, terrain.Depth - 1u);
            const float spanZ = static_cast<float>(std::max(1u, endZ - cz * step)) * terrain.Spacing;
            for (std::uint32_t cx = 0u; cx < cxCount; ++cx) {
                const float cMinX = static_cast<float>(cx * step) * terrain.Spacing;
                const std::uint32_t endX = std::min((cx + 1u) * step, terrain.Width - 1u);
                const float spanX = static_cast<float>(std::max(1u, endX - cx * step)) * terrain.Spacing;
                const std::uint32_t chunkIdx = cz * cxCount + cx;

                for (std::uint32_t py = 0u; py < res; ++py) {
                    const float lz = cMinZ + (static_cast<float>(py) / static_cast<float>(std::max(1u, res - 1u))) * spanZ;
                    for (std::uint32_t px = 0u; px < res; ++px) {
                        const float lx = cMinX + (static_cast<float>(px) / static_cast<float>(std::max(1u, res - 1u))) * spanX;
                        const float localPt[3]{lx, terrain.Elevation, lz};
                        float worldPt[3]{};
                        TransformPoint(xf, localPt, worldPt);

                        if (worldPt[0] < curveMinX || worldPt[0] > curveMaxX ||
                            worldPt[2] < curveMinZ || worldPt[2] > curveMaxZ) {
                            continue;
                        }

                        const Kite::SDK::Contracts::SplineSampleV1* bestSample = nullptr;
                        float distXZ = 0.0f;
                        float signedLat = 0.0f;
                        findClosestSample(worldPt[0], worldPt[2], bestSample, distXZ, signedLat);
                        if (!bestSample) continue;

                        const float halfRoad = std::max(0.25f, bestSample->Width * 0.5f);
                        const float paintFalloff = std::max(0.25f, embank * 0.5f);
                        if (distXZ > halfRoad + paintFalloff) continue;

                        float alpha = 1.0f;
                        if (distXZ > halfRoad) {
                            const float t = std::clamp((distXZ - halfRoad) / paintFalloff, 0.0f, 1.0f);
                            alpha = 0.5f * (1.0f + std::cos(t * 3.14159265359f));
                        }
                        const std::uint8_t maskU8 =
                            static_cast<std::uint8_t>(std::clamp(std::llround(alpha * 255.0f), 0ll, 255ll));
                        if (maskU8 == 0u) continue;

                        if (terrain.LayerStack.WriteSplatDelta(
                                terrain, layer.LayerId, chunkIdx, px, py, roadWeights.data(), maskU8)) {
                            outModMask |= 0x4u;
                            ExpandBounds3(outLocalMin3, outLocalMax3,
                                          lx - terrain.Spacing, terrain.Elevation - 1.0f, lz - terrain.Spacing,
                                          lx + terrain.Spacing, terrain.Elevation + 1.0f, lz + terrain.Spacing);
                            anyWritten = true;
                        }
                    }
                }
            }
        }
    }

    return anyWritten;
}

float ComputeJunctionExcessDist(const Kite::SDK::Contracts::SplineJunctionFootprintV1& fp,
                                float wx,
                                float wz) noexcept {
    const float dx = wx - fp.Center[0];
    const float dz = wz - fp.Center[2];
    const float distC = std::hypot(dx, dz);
    const float coreR = std::max(2.0f, fp.Radius * 0.72f);
    float bestExcess = std::max(0.0f, distC - coreR);

    const float reach = std::max(coreR, fp.Radius * 1.15f);
    const std::uint8_t nArms = std::min<std::uint8_t>(fp.ArmCount, 8u);
    for (std::uint8_t i = 0u; i < nArms; ++i) {
        const float dirX = fp.ArmDirsXZ[i][0];
        const float dirZ = fp.ArmDirsXZ[i][1];
        const float proj = dx * dirX + dz * dirZ;
        if (proj < 0.0f || proj > reach) continue;
        const float lat = std::abs(dx * (-dirZ) + dz * dirX);
        const float hw = std::max(0.5f, fp.ArmWidths[i] * 0.5f);
        bestExcess = std::min(bestExcess, std::max(0.0f, lat - hw));
    }
    return bestExcess;
}

bool PopulateJunctionLayerTiles(const Kite::SDK::RuntimeServices* services,
                                const Kite::SDK::Contracts::SplineJunctionFootprintV1& fp,
                                std::uint64_t owner,
                                NativeTerrain& terrain,
                                TerrainEditLayer& layer,
                                float outLocalMin3[3],
                                float outLocalMax3[3],
                                std::uint32_t& outModMask) {
    outModMask = 0u;
    outLocalMin3[0] = outLocalMin3[1] = outLocalMin3[2] = std::numeric_limits<float>::max();
    outLocalMax3[0] = outLocalMax3[1] = outLocalMax3[2] = std::numeric_limits<float>::lowest();
    layer.HeightTiles.clear();
    layer.SplatTiles.clear();
    if (fp.Valid == 0u || fp.Radius <= 0.1f) return false;

    const float embank = std::max(0.0f, layer.CarveEmbankmentWidth);
    const float reach = fp.Radius * 1.2f + embank;
    const float jMinX = fp.Center[0] - reach;
    const float jMaxX = fp.Center[0] + reach;
    const float jMinZ = fp.Center[2] - reach;
    const float jMaxZ = fp.Center[2] + reach;

    Kite::SDK::Transform xf{{0.0f, 0.0f, 0.0f}, {1.0f, 0.0f, 0.0f, 0.0f}, {1.0f, 1.0f, 1.0f}};
    if (services && services->GetTransform && terrain.EntityId != 0u) {
        (void)services->GetTransform(services->User, owner, {terrain.SceneId, terrain.EntityId}, &xf);
    }
    const float invScaleY = (std::abs(xf.Scale[1]) > 1e-6f) ? (1.0f / xf.Scale[1]) : 1.0f;
    const float targetWorldY = fp.Center[1] + layer.CarveHeightOffset;
    const float targetLocalH = (targetWorldY - xf.Position[1]) * invScaleY - terrain.Elevation;

    const auto& baseHeights = (terrain.LayerStack.Initialized &&
                               terrain.LayerStack.BaseHeights.size() == terrain.Heights.size())
        ? terrain.LayerStack.BaseHeights
        : terrain.Heights;

    bool anyWritten = false;
    for (std::uint32_t z = 0u; z < terrain.Depth; ++z) {
        const float lz = static_cast<float>(z) * terrain.Spacing;
        for (std::uint32_t x = 0u; x < terrain.Width; ++x) {
            const float lx = static_cast<float>(x) * terrain.Spacing;
            const std::size_t idx = static_cast<std::size_t>(z) * terrain.Width + x;
            const float baseH = baseHeights[idx];
            const float localPt[3]{lx, terrain.Elevation + baseH, lz};
            float worldPt[3]{};
            TransformPoint(xf, localPt, worldPt);

            if (worldPt[0] < jMinX || worldPt[0] > jMaxX || worldPt[2] < jMinZ || worldPt[2] > jMaxZ) {
                continue;
            }
            const float excess = ComputeJunctionExcessDist(fp, worldPt[0], worldPt[2]);
            if (excess > embank) continue;

            float blend = 1.0f;
            if (excess > 0.0f) {
                if (embank <= 1e-4f) continue;
                const float t = std::clamp(excess / embank, 0.0f, 1.0f);
                blend = 0.5f * (1.0f + std::cos(t * 3.14159265359f));
            }
            const std::uint8_t maskU8 = static_cast<std::uint8_t>(std::clamp(std::llround(blend * 255.0f), 0ll, 255ll));
            if (maskU8 == 0u) continue;

            if (terrain.LayerStack.WriteHeightDelta(terrain, layer.LayerId, x, z, targetLocalH, maskU8)) {
                outModMask |= 0x3u;
                ExpandBounds3(outLocalMin3, outLocalMax3,
                              lx - terrain.Spacing, terrain.Elevation + std::min(baseH, targetLocalH), lz - terrain.Spacing,
                              lx + terrain.Spacing, terrain.Elevation + std::max(baseH, targetLocalH), lz + terrain.Spacing);
                anyWritten = true;
            }
        }
    }

    if (layer.CarveRoadLayerIndex >= 0 &&
        static_cast<std::uint32_t>(layer.CarveRoadLayerIndex) < terrain.Layers.size()) {
        terrain.LayerStack.EnsureBaseSplatsCaptured(terrain);
        const std::uint32_t activeLayers = static_cast<std::uint32_t>(
            std::min<std::size_t>(terrain.Layers.size(), 8u));
        const std::uint32_t roadLayer = static_cast<std::uint32_t>(layer.CarveRoadLayerIndex);
        const std::uint32_t step = (terrain.ChunkSize > 1u) ? (terrain.ChunkSize - 1u) : 1u;
        const std::uint32_t cxCount = terrain.ChunksX();
        const std::uint32_t czCount = terrain.ChunksZ();
        const std::uint32_t res = terrain.SplatResolutionPerChunk;

        std::array<float, 8> fw{};
        fw[roadLayer] = 1.0f;
        const auto roadWeights = QuantizeRoadBlendSum255(fw, activeLayers);
        const float paintFalloff = std::max(0.25f, embank * 0.5f);

        for (std::uint32_t cz = 0u; cz < czCount; ++cz) {
            const float cMinZ = static_cast<float>(cz * step) * terrain.Spacing;
            const std::uint32_t endZ = std::min((cz + 1u) * step, terrain.Depth - 1u);
            const float spanZ = static_cast<float>(std::max(1u, endZ - cz * step)) * terrain.Spacing;
            for (std::uint32_t cx = 0u; cx < cxCount; ++cx) {
                const float cMinX = static_cast<float>(cx * step) * terrain.Spacing;
                const std::uint32_t endX = std::min((cx + 1u) * step, terrain.Width - 1u);
                const float spanX = static_cast<float>(std::max(1u, endX - cx * step)) * terrain.Spacing;
                const std::uint32_t chunkIdx = cz * cxCount + cx;

                for (std::uint32_t py = 0u; py < res; ++py) {
                    const float lz = cMinZ + (static_cast<float>(py) / static_cast<float>(std::max(1u, res - 1u))) * spanZ;
                    for (std::uint32_t px = 0u; px < res; ++px) {
                        const float lx = cMinX + (static_cast<float>(px) / static_cast<float>(std::max(1u, res - 1u))) * spanX;
                        const float localPt[3]{lx, terrain.Elevation, lz};
                        float worldPt[3]{};
                        TransformPoint(xf, localPt, worldPt);

                        if (worldPt[0] < jMinX || worldPt[0] > jMaxX || worldPt[2] < jMinZ || worldPt[2] > jMaxZ) {
                            continue;
                        }
                        const float excess = ComputeJunctionExcessDist(fp, worldPt[0], worldPt[2]);
                        if (excess > paintFalloff) continue;

                        float alpha = 1.0f;
                        if (excess > 0.0f) {
                            const float t = std::clamp(excess / paintFalloff, 0.0f, 1.0f);
                            alpha = 0.5f * (1.0f + std::cos(t * 3.14159265359f));
                        }
                        const std::uint8_t maskU8 =
                            static_cast<std::uint8_t>(std::clamp(std::llround(alpha * 255.0f), 0ll, 255ll));
                        if (maskU8 == 0u) continue;

                        if (terrain.LayerStack.WriteSplatDelta(
                                terrain, layer.LayerId, chunkIdx, px, py, roadWeights.data(), maskU8)) {
                            outModMask |= 0x4u;
                            ExpandBounds3(outLocalMin3, outLocalMax3,
                                          lx - terrain.Spacing, terrain.Elevation - 1.0f, lz - terrain.Spacing,
                                          lx + terrain.Spacing, terrain.Elevation + 1.0f, lz + terrain.Spacing);
                            anyWritten = true;
                        }
                    }
                }
            }
        }
    }
    return anyWritten;
}

} // namespace

bool SplineCarveUndoSnapshot::Apply(NativeTerrain& terrain, bool redo) const noexcept {
    if (IsEmpty() || !terrain.Valid()) return false;
    terrain.EnsureRuntimeStorage(false);
    terrain.LayerStack.EnsureBaseCaptured(terrain);

    if (redo) {
        if (HasAfterLayer) {
            if (auto* existing = terrain.LayerStack.FindLayer(AfterLayer.LayerId)) {
                *existing = AfterLayer;
            } else {
                terrain.LayerStack.EditLayers.push_back(AfterLayer);
                terrain.LayerStack.NextLayerId = std::max(terrain.LayerStack.NextLayerId, AfterLayer.LayerId + 1u);
            }
        }
    } else {
        const std::uint32_t targetId = HasAfterLayer ? AfterLayer.LayerId : BeforeLayer.LayerId;
        if (HadBeforeLayer) {
            if (auto* existing = terrain.LayerStack.FindLayer(targetId)) {
                *existing = BeforeLayer;
            } else {
                terrain.LayerStack.EditLayers.push_back(BeforeLayer);
            }
        } else if (targetId != 0u) {
            (void)terrain.LayerStack.RemoveLayer(targetId);
        }
    }

    terrain.LayerStack.RecompositeChunks(terrain, AffectedChunks);
    return true;
}

bool TerrainSplineCarver::CarveSplineIntoTerrain(const Kite::SDK::RuntimeServices* services,
                                                 const Kite::SDK::PluginBusService* bus,
                                                 std::uint64_t owner,
                                                 NativeTerrain& terrain,
                                                 std::uint64_t splineEntityId,
                                                 const SplineCarveSettings& settings,
                                                 SplineCarveUndoSnapshot& outSnapshot) {
    outSnapshot = {};
    outSnapshot.SceneId = terrain.SceneId;
    outSnapshot.EntityId = terrain.EntityId;
    if (!services || !bus || !bus->QueryPluginInterface || owner == 0u ||
        terrain.SceneId == 0u || !terrain.Valid()) {
        return false;
    }

    const auto* splineApi = static_cast<const Kite::SDK::Contracts::SplineCurveInterfaceV1*>(
        bus->QueryPluginInterface(
            bus->User,
            owner,
            Kite::SDK::Contracts::kSplineCurveInterfaceV1,
            sizeof(Kite::SDK::Contracts::SplineCurveInterfaceV1)));
    if (!splineApi || !splineApi->GetTotalLength || !splineApi->SampleAtDistance) {
        return false;
    }

    std::uint64_t targetSpline = splineEntityId;
    if (targetSpline == 0u && splineApi->ListSceneSplines) {
        std::uint64_t ids[1]{0u};
        if (splineApi->ListSceneSplines(splineApi->User, terrain.SceneId, ids, 1u) > 0u) {
            targetSpline = ids[0];
        }
    }
    if (targetSpline == 0u) return false;

    terrain.EnsureRuntimeStorage(false);
    terrain.LayerStack.EnsureBaseCaptured(terrain);

    TerrainEditLayer* layer = terrain.LayerStack.FindLayerBySpline(targetSpline);
    std::vector<std::uint32_t> oldAffected;
    const bool createdNew = (layer == nullptr);
    if (layer) {
        if (layer->IsLocked()) return false;
        outSnapshot.HadBeforeLayer = true;
        outSnapshot.BeforeLayer = *layer;
        oldAffected = terrain.LayerStack.CollectLayerAffectedChunks(terrain, *layer);
    } else {
        const std::string layerName = "SplineCarve_" + std::to_string(targetSpline);
        const std::uint32_t id = terrain.LayerStack.CreateLayer(
            layerName.c_str(),
            TerrainEditLayerKind::SplineCarve,
            TerrainLayerBlendMode::Alpha,
            1.0f,
            targetSpline);
        layer = terrain.LayerStack.FindLayer(id);
    }
    if (!layer) return false;

    layer->CarveEmbankmentWidth = settings.EmbankmentWidth;
    layer->CarveRoadLayerIndex = settings.RoadLayerIndex;
    layer->CarveHeightOffset = settings.HeightOffset;

    if (!PopulateSplineLayerTiles(services, splineApi, owner, terrain, targetSpline, *layer,
                                  outSnapshot.BoundsMin, outSnapshot.BoundsMax, outSnapshot.ModificationMask)) {
        if (createdNew) {
            (void)terrain.LayerStack.RemoveLayer(layer->LayerId);
        } else if (outSnapshot.HadBeforeLayer) {
            *layer = outSnapshot.BeforeLayer;
        }
        return false;
    }

    std::vector<std::uint32_t> newAffected = terrain.LayerStack.CollectLayerAffectedChunks(terrain, *layer);
    std::unordered_set<std::uint32_t> unionSet(oldAffected.begin(), oldAffected.end());
    unionSet.insert(newAffected.begin(), newAffected.end());
    outSnapshot.AffectedChunks.assign(unionSet.begin(), unionSet.end());
    std::sort(outSnapshot.AffectedChunks.begin(), outSnapshot.AffectedChunks.end());

    outSnapshot.HasAfterLayer = true;
    outSnapshot.AfterLayer = *layer;

    terrain.LayerStack.RecompositeChunks(terrain, outSnapshot.AffectedChunks);
    return !outSnapshot.IsEmpty();
}

bool TerrainSplineCarver::CarveJunctionIntoTerrain(const Kite::SDK::RuntimeServices* services,
                                                   const Kite::SDK::PluginBusService* bus,
                                                   std::uint64_t owner,
                                                   NativeTerrain& terrain,
                                                   std::uint64_t junctionEntityId,
                                                   const SplineCarveSettings& settings,
                                                   SplineCarveUndoSnapshot& outSnapshot) {
    outSnapshot = {};
    outSnapshot.SceneId = terrain.SceneId;
    outSnapshot.EntityId = terrain.EntityId;
    if (!services || !bus || !bus->QueryPluginInterface || owner == 0u ||
        terrain.SceneId == 0u || !terrain.Valid()) {
        return false;
    }

    const auto* junctionApi = static_cast<const Kite::SDK::Contracts::SplineJunctionInterfaceV1*>(
        bus->QueryPluginInterface(
            bus->User,
            owner,
            Kite::SDK::Contracts::kSplineJunctionInterfaceV1,
            sizeof(Kite::SDK::Contracts::SplineJunctionInterfaceV1)));
    if (!junctionApi || !junctionApi->GetJunctionFootprint) {
        return false;
    }

    std::uint64_t targetJunction = junctionEntityId;
    if (targetJunction == 0u && junctionApi->ListSceneJunctions) {
        std::uint64_t ids[1]{0u};
        if (junctionApi->ListSceneJunctions(junctionApi->User, terrain.SceneId, ids, 1u) > 0u) {
            targetJunction = ids[0];
        }
    }
    if (targetJunction == 0u) return false;

    Kite::SDK::Contracts::SplineJunctionFootprintV1 fp{};
    fp.StructSize = sizeof(fp);
    fp.Version = Kite::SDK::Version;
    if (!junctionApi->GetJunctionFootprint(junctionApi->User, terrain.SceneId, targetJunction, &fp) ||
        fp.Valid == 0u) {
        return false;
    }

    terrain.EnsureRuntimeStorage(false);
    terrain.LayerStack.EnsureBaseCaptured(terrain);

    TerrainEditLayer* layer = terrain.LayerStack.FindLayerBySpline(targetJunction);
    std::vector<std::uint32_t> oldAffected;
    const bool createdNew = (layer == nullptr);
    if (layer) {
        if (layer->IsLocked()) return false;
        outSnapshot.HadBeforeLayer = true;
        outSnapshot.BeforeLayer = *layer;
        oldAffected = terrain.LayerStack.CollectLayerAffectedChunks(terrain, *layer);
    } else {
        const std::string layerName = "JunctionCarve_" + std::to_string(targetJunction);
        const std::uint32_t id = terrain.LayerStack.CreateLayer(
            layerName.c_str(),
            TerrainEditLayerKind::SplineCarve,
            TerrainLayerBlendMode::Alpha,
            1.0f,
            targetJunction);
        layer = terrain.LayerStack.FindLayer(id);
    }
    if (!layer) return false;

    layer->CarveEmbankmentWidth = settings.EmbankmentWidth;
    layer->CarveRoadLayerIndex = settings.RoadLayerIndex;
    layer->CarveHeightOffset = settings.HeightOffset;

    if (!PopulateJunctionLayerTiles(services, fp, owner, terrain, *layer,
                                    outSnapshot.BoundsMin, outSnapshot.BoundsMax, outSnapshot.ModificationMask)) {
        if (createdNew) {
            (void)terrain.LayerStack.RemoveLayer(layer->LayerId);
        } else if (outSnapshot.HadBeforeLayer) {
            *layer = outSnapshot.BeforeLayer;
        }
        return false;
    }

    std::vector<std::uint32_t> newAffected = terrain.LayerStack.CollectLayerAffectedChunks(terrain, *layer);
    std::unordered_set<std::uint32_t> unionSet(oldAffected.begin(), oldAffected.end());
    unionSet.insert(newAffected.begin(), newAffected.end());
    outSnapshot.AffectedChunks.assign(unionSet.begin(), unionSet.end());
    std::sort(outSnapshot.AffectedChunks.begin(), outSnapshot.AffectedChunks.end());

    outSnapshot.HasAfterLayer = true;
    outSnapshot.AfterLayer = *layer;
    terrain.LayerStack.RecompositeChunks(terrain, outSnapshot.AffectedChunks);
    return !outSnapshot.IsEmpty();
}

bool TerrainSplineCarver::RefreshLinkedSplineLayer(const Kite::SDK::RuntimeServices* services,
                                                   const Kite::SDK::PluginBusService* bus,
                                                   std::uint64_t owner,
                                                   NativeTerrain& terrain,
                                                   std::uint64_t splineEntityId,
                                                   float outLocalMin3[3],
                                                   float outLocalMax3[3],
                                                   std::uint32_t& outModMask) {
    outModMask = 0u;
    if (splineEntityId == 0u || !terrain.Valid()) return false;

    TerrainEditLayer* layer = terrain.LayerStack.FindLayerBySpline(splineEntityId);
    if (!layer || layer->IsLocked()) return false;

    const std::vector<std::uint32_t> oldChunks = terrain.LayerStack.CollectLayerAffectedChunks(terrain, *layer);
    const std::uint32_t layerId = layer->LayerId;

    const Kite::SDK::Contracts::SplineCurveInterfaceV1* splineApi = nullptr;
    if (bus && bus->QueryPluginInterface && owner != 0u) {
        splineApi = static_cast<const Kite::SDK::Contracts::SplineCurveInterfaceV1*>(
            bus->QueryPluginInterface(
                bus->User,
                owner,
                Kite::SDK::Contracts::kSplineCurveInterfaceV1,
                sizeof(Kite::SDK::Contracts::SplineCurveInterfaceV1)));
    }

    float len = 0.0f;
    const bool splineAlive = splineApi && splineApi->GetTotalLength &&
        splineApi->GetTotalLength(splineApi->User, terrain.SceneId, splineEntityId, &len) && len > 1e-4f;

    if (!splineAlive) {
        // Also check whether this linked UUID is a road Junction rather than a Spline
        const Kite::SDK::Contracts::SplineJunctionInterfaceV1* junctionApi = nullptr;
        if (bus && bus->QueryPluginInterface && owner != 0u) {
            junctionApi = static_cast<const Kite::SDK::Contracts::SplineJunctionInterfaceV1*>(
                bus->QueryPluginInterface(
                    bus->User,
                    owner,
                    Kite::SDK::Contracts::kSplineJunctionInterfaceV1,
                    sizeof(Kite::SDK::Contracts::SplineJunctionInterfaceV1)));
        }
        Kite::SDK::Contracts::SplineJunctionFootprintV1 fp{};
        fp.StructSize = sizeof(fp);
        fp.Version = Kite::SDK::Version;
        if (junctionApi && junctionApi->GetJunctionFootprint &&
            junctionApi->GetJunctionFootprint(junctionApi->User, terrain.SceneId, splineEntityId, &fp) &&
            fp.Valid != 0u) {
            if (!PopulateJunctionLayerTiles(services, fp, owner, terrain, *layer,
                                            outLocalMin3, outLocalMax3, outModMask)) {
                layer->HeightTiles.clear();
                layer->SplatTiles.clear();
                terrain.LayerStack.RecompositeChunks(terrain, oldChunks);
                outModMask = 0x7u;
                return true;
            }
            std::vector<std::uint32_t> newChunks = terrain.LayerStack.CollectLayerAffectedChunks(terrain, *layer);
            std::unordered_set<std::uint32_t> unionSet(oldChunks.begin(), oldChunks.end());
            unionSet.insert(newChunks.begin(), newChunks.end());
            std::vector<std::uint32_t> unionChunks(unionSet.begin(), unionSet.end());
            std::sort(unionChunks.begin(), unionChunks.end());
            terrain.LayerStack.RecompositeChunks(terrain, unionChunks);
            outModMask |= 0x3u;
            return true;
        }

        // Spline/Junction was removed: delete its carve layer and recomposite affected chunks back to base terrain.
        (void)terrain.LayerStack.RemoveLayer(layerId);
        if (!oldChunks.empty()) {
            terrain.LayerStack.RecompositeChunks(terrain, oldChunks);
        } else {
            terrain.LayerStack.RecompositeAll(terrain);
        }
        outLocalMin3[0] = 0.0f;
        outLocalMin3[1] = terrain.Elevation + terrain.MinHeight;
        outLocalMin3[2] = 0.0f;
        outLocalMax3[0] = static_cast<float>(terrain.Width > 0u ? terrain.Width - 1u : 0u) * terrain.Spacing;
        outLocalMax3[1] = terrain.Elevation + terrain.MaxHeight;
        outLocalMax3[2] = static_cast<float>(terrain.Depth > 0u ? terrain.Depth - 1u : 0u) * terrain.Spacing;
        outModMask = 0x7u;
        return true;
    }

    if (!PopulateSplineLayerTiles(services, splineApi, owner, terrain, splineEntityId, *layer,
                                  outLocalMin3, outLocalMax3, outModMask)) {
        // Spline collapsed or moved outside terrain: clear tiles and restore old chunks.
        layer->HeightTiles.clear();
        layer->SplatTiles.clear();
        terrain.LayerStack.RecompositeChunks(terrain, oldChunks);
        outModMask = 0x7u;
        return true;
    }

    std::vector<std::uint32_t> newChunks = terrain.LayerStack.CollectLayerAffectedChunks(terrain, *layer);
    std::unordered_set<std::uint32_t> unionSet(oldChunks.begin(), oldChunks.end());
    unionSet.insert(newChunks.begin(), newChunks.end());
    std::vector<std::uint32_t> unionChunks(unionSet.begin(), unionSet.end());
    std::sort(unionChunks.begin(), unionChunks.end());
    terrain.LayerStack.RecompositeChunks(terrain, unionChunks);
    outModMask |= 0x3u;
    return true;
}

} // namespace KiteTerrain
