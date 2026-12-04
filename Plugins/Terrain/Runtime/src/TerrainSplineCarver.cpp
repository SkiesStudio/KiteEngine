#include <KiteTerrain/TerrainSplineCarver.hpp>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <vector>

namespace KiteTerrain {

namespace {

void MarkVertexAndSharedChunksDirty(NativeTerrain& data, std::uint32_t vx, std::uint32_t vz, std::uint32_t mask) noexcept {
    const std::uint32_t cxCount = data.ChunksX();
    const std::uint32_t czCount = data.ChunksZ();
    if (cxCount == 0u || czCount == 0u) return;
    const std::uint32_t step = (data.ChunkSize > 1u) ? (data.ChunkSize - 1u) : 1u;
    const std::uint32_t combined = (mask & 0x7u) | ((mask & 0x7u) << 3u);
    for (std::uint32_t cz = 0u; cz < czCount; ++cz) {
        const std::uint32_t startZ = cz * step;
        const std::uint32_t endZ = std::min(startZ + step, data.Depth - 1u);
        if (vz < startZ || vz > endZ) continue;
        for (std::uint32_t cx = 0u; cx < cxCount; ++cx) {
            const std::uint32_t startX = cx * step;
            const std::uint32_t endX = std::min(startX + step, data.Width - 1u);
            if (vx < startX || vx > endX) continue;
            const std::uint32_t idx = cz * cxCount + cx;
            if (idx < data.Chunks.size()) {
                data.Chunks[idx].DirtyFlags |= combined;
            }
        }
    }
}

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

void ExpandBounds3(SplineCarveUndoSnapshot& s,
                   float minX, float minY, float minZ,
                   float maxX, float maxY, float maxZ) noexcept {
    s.BoundsMin[0] = std::min(s.BoundsMin[0], minX);
    s.BoundsMin[1] = std::min(s.BoundsMin[1], minY);
    s.BoundsMin[2] = std::min(s.BoundsMin[2], minZ);
    s.BoundsMax[0] = std::max(s.BoundsMax[0], maxX);
    s.BoundsMax[1] = std::max(s.BoundsMax[1], maxY);
    s.BoundsMax[2] = std::max(s.BoundsMax[2], maxZ);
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

} // namespace

bool SplineCarveUndoSnapshot::Apply(NativeTerrain& terrain, bool redo) const noexcept {
    if (IsEmpty() || !terrain.Valid()) return false;
    terrain.EnsureRuntimeStorage(false);

    for (const auto& h : HeightDeltas) {
        if (h.X < terrain.Width && h.Z < terrain.Depth) {
            terrain.Heights[static_cast<std::size_t>(h.Z) * terrain.Width + h.X] =
                redo ? h.NewHeight : h.OldHeight;
            MarkVertexAndSharedChunksDirty(terrain, h.X, h.Z, 0x1u);
        }
    }
    const std::uint32_t res = terrain.SplatResolutionPerChunk;
    const std::size_t sliceBytes = static_cast<std::size_t>(res) * res * 4u;
    for (const auto& sp : SplatDeltas) {
        if (sp.ChunkIdx < terrain.Chunks.size() && sp.PX < res && sp.PY < res) {
            auto& c = terrain.Chunks[sp.ChunkIdx];
            if (c.Splat0RGBA.size() == sliceBytes && c.Splat1RGBA.size() == sliceBytes) {
                const auto& w = redo ? sp.NewWeights : sp.OldWeights;
                const std::size_t off = (static_cast<std::size_t>(sp.PY) * res + sp.PX) * 4u;
                std::memcpy(c.Splat0RGBA.data() + off, w.data(), 4u);
                std::memcpy(c.Splat1RGBA.data() + off, w.data() + 4u, 4u);
                c.DirtyFlags |= (0x4u | (0x4u << 3u));
                terrain.SplatsDirty = true;
            }
        }
    }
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
        return false; // Degrades cleanly when kite.spline is disabled
    }

    std::uint64_t targetSpline = splineEntityId;
    if (targetSpline == 0u && splineApi->ListSceneSplines) {
        std::uint64_t ids[1]{0u};
        if (splineApi->ListSceneSplines(splineApi->User, terrain.SceneId, ids, 1u) > 0u) {
            targetSpline = ids[0];
        }
    }
    if (targetSpline == 0u) {
        return false;
    }

    float totalLength = 0.0f;
    if (!splineApi->GetTotalLength(splineApi->User, terrain.SceneId, targetSpline, &totalLength) ||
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
    if (samples.empty()) {
        return false;
    }

    const float embank = std::max(0.0f, settings.EmbankmentWidth);
    const float reach = maxHalfWidth + embank;
    curveMinX -= reach;
    curveMaxX += reach;
    curveMinZ -= reach;
    curveMaxZ += reach;

    Kite::SDK::Transform xf{{0.0f, 0.0f, 0.0f}, {1.0f, 0.0f, 0.0f, 0.0f}, {1.0f, 1.0f, 1.0f}};
    if (services->GetTransform && terrain.EntityId != 0u) {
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

    terrain.EnsureRuntimeStorage(false);
    bool modified = false;

    for (std::uint32_t z = 0u; z < terrain.Depth; ++z) {
        const float lz = static_cast<float>(z) * terrain.Spacing;
        for (std::uint32_t x = 0u; x < terrain.Width; ++x) {
            const float lx = static_cast<float>(x) * terrain.Spacing;
            const std::size_t idx = static_cast<std::size_t>(z) * terrain.Width + x;
            const float oldLocalH = terrain.Heights[idx];
            const float localPt[3]{lx, terrain.Elevation + oldLocalH, lz};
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

            const float bankOffset = std::clamp(signedLat, -halfRoad, halfRoad) * bestSample->Right[1];
            const float targetWorldY = bestSample->Position[1] + settings.HeightOffset + bankOffset;
            const float blendedWorldY = worldPt[1] + (targetWorldY - worldPt[1]) * blend;
            const float newLocalH = (blendedWorldY - xf.Position[1]) * invScaleY - terrain.Elevation;

            if (std::abs(newLocalH - oldLocalH) > 1e-5f) {
                terrain.Heights[idx] = newLocalH;
                MarkVertexAndSharedChunksDirty(terrain, x, z, 0x1u);
                outSnapshot.HeightDeltas.push_back(CarveHeightDelta{x, z, oldLocalH, newLocalH});
                outSnapshot.ModificationMask |= 0x1u;
                ExpandBounds3(outSnapshot,
                              lx - terrain.Spacing, terrain.Elevation + std::min(oldLocalH, newLocalH), lz - terrain.Spacing,
                              lx + terrain.Spacing, terrain.Elevation + std::max(oldLocalH, newLocalH), lz + terrain.Spacing);
                modified = true;
            }
        }
    }

    if (settings.RoadLayerIndex >= 0 &&
        static_cast<std::uint32_t>(settings.RoadLayerIndex) < terrain.Layers.size()) {
        const std::uint32_t activeLayers = static_cast<std::uint32_t>(
            std::min<std::size_t>(terrain.Layers.size(), 8u));
        const std::uint32_t roadLayer = static_cast<std::uint32_t>(settings.RoadLayerIndex);
        const std::uint32_t step = (terrain.ChunkSize > 1u) ? (terrain.ChunkSize - 1u) : 1u;
        const std::uint32_t cxCount = terrain.ChunksX();
        const std::uint32_t czCount = terrain.ChunksZ();
        const std::uint32_t res = terrain.SplatResolutionPerChunk;

        for (std::uint32_t cz = 0u; cz < czCount; ++cz) {
            const float cMinZ = static_cast<float>(cz * step) * terrain.Spacing;
            const std::uint32_t endZ = std::min((cz + 1u) * step, terrain.Depth - 1u);
            const float spanZ = static_cast<float>(std::max(1u, endZ - cz * step)) * terrain.Spacing;
            for (std::uint32_t cx = 0u; cx < cxCount; ++cx) {
                const float cMinX = static_cast<float>(cx * step) * terrain.Spacing;
                const std::uint32_t endX = std::min((cx + 1u) * step, terrain.Width - 1u);
                const float spanX = static_cast<float>(std::max(1u, endX - cx * step)) * terrain.Spacing;
                const std::uint32_t chunkIdx = cz * cxCount + cx;
                auto& chunk = terrain.Chunks[chunkIdx];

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

                        const std::size_t off = (static_cast<std::size_t>(py) * res + px) * 4u;
                        std::array<std::uint8_t, 8> oldW{};
                        std::memcpy(oldW.data(), chunk.Splat0RGBA.data() + off, 4u);
                        std::memcpy(oldW.data() + 4u, chunk.Splat1RGBA.data() + off, 4u);

                        std::array<float, 8> fw{};
                        for (std::uint32_t l = 0u; l < activeLayers; ++l) {
                            fw[l] = static_cast<float>(oldW[l]) / 255.0f;
                        }
                        fw[roadLayer] = std::max(fw[roadLayer], alpha);
                        const float rem = std::max(0.0f, 1.0f - fw[roadLayer]);
                        float otherSum = 0.0f;
                        for (std::uint32_t l = 0u; l < activeLayers; ++l) {
                            if (l != roadLayer) otherSum += fw[l];
                        }
                        if (otherSum > 1e-6f) {
                            const float s = rem / otherSum;
                            for (std::uint32_t l = 0u; l < activeLayers; ++l) {
                                if (l != roadLayer) fw[l] *= s;
                            }
                        }

                        const auto nextW = QuantizeRoadBlendSum255(fw, activeLayers);
                        if (std::memcmp(oldW.data(), nextW.data(), 8u) != 0) {
                            std::memcpy(chunk.Splat0RGBA.data() + off, nextW.data(), 4u);
                            std::memcpy(chunk.Splat1RGBA.data() + off, nextW.data() + 4u, 4u);
                            chunk.DirtyFlags |= (0x4u | (0x4u << 3u));
                            terrain.SplatsDirty = true;

                            CarveSplatDelta sd{};
                            sd.ChunkIdx = chunkIdx;
                            sd.PX = px;
                            sd.PY = py;
                            sd.OldWeights = oldW;
                            sd.NewWeights = nextW;
                            outSnapshot.SplatDeltas.push_back(sd);
                            outSnapshot.ModificationMask |= 0x4u;
                            ExpandBounds3(outSnapshot,
                                          lx - terrain.Spacing, terrain.Elevation - 1.0f, lz - terrain.Spacing,
                                          lx + terrain.Spacing, terrain.Elevation + 1.0f, lz + terrain.Spacing);
                            modified = true;
                        }
                    }
                }
            }
        }
    }

    if (outSnapshot.ModificationMask & 0x1u) {
        outSnapshot.ModificationMask |= 0x2u; // ensure downstream physics/nav refreshes cover height edits
    }
    return modified && !outSnapshot.IsEmpty();
}

} // namespace KiteTerrain
