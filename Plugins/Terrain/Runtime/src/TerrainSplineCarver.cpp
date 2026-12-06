#include "TerrainSplineCarverInternal.hpp"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <limits>
#include <unordered_set>
#include <vector>

namespace KiteTerrain::detail {

void CarverTransformPoint(const Kite::SDK::Transform& t, const float* point, float* out) noexcept {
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

void CarverWorldToLocal(const Kite::SDK::Transform& t, const float* world3, float* local3) noexcept {
    const float v[3]{world3[0] - t.Position[0], world3[1] - t.Position[1], world3[2] - t.Position[2]};
    const float qw = t.Rotation[0], qx = -t.Rotation[1], qy = -t.Rotation[2], qz = -t.Rotation[3];
    const float cross[3]{
        2.0f * (qy * v[2] - qz * v[1]),
        2.0f * (qz * v[0] - qx * v[2]),
        2.0f * (qx * v[1] - qy * v[0])
    };
    const float unrot[3]{
        v[0] + qw * cross[0] + qy * cross[2] - qz * cross[1],
        v[1] + qw * cross[1] + qz * cross[0] - qx * cross[2],
        v[2] + qw * cross[2] + qx * cross[1] - qy * cross[0]
    };
    local3[0] = (std::abs(t.Scale[0]) > 1e-6f) ? (unrot[0] / t.Scale[0]) : unrot[0];
    local3[1] = (std::abs(t.Scale[1]) > 1e-6f) ? (unrot[1] / t.Scale[1]) : unrot[1];
    local3[2] = (std::abs(t.Scale[2]) > 1e-6f) ? (unrot[2] / t.Scale[2]) : unrot[2];
}

void CarverExpandBounds3(float min3[3], float max3[3],
                         float minX, float minY, float minZ,
                         float maxX, float maxY, float maxZ) noexcept {
    min3[0] = std::min(min3[0], minX);
    min3[1] = std::min(min3[1], minY);
    min3[2] = std::min(min3[2], minZ);
    max3[0] = std::max(max3[0], maxX);
    max3[1] = std::max(max3[1], maxY);
    max3[2] = std::max(max3[2], maxZ);
}

std::array<std::uint8_t, 8> CarverQuantizeWeights(const std::array<float, 8>& weights, std::uint32_t activeLayers) noexcept {
    const std::uint32_t n = std::clamp(activeLayers, 1u, 8u);
    float sum = 0.0f;
    for (std::uint32_t i = 0u; i < n; ++i) sum += std::max(0.0f, weights[i]);
    std::array<std::uint8_t, 8> out{};
    if (sum <= 1e-6f) { out[0] = 255u; return out; }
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
        for (std::uint32_t i = 1u; i < n; ++i) if (frac[i] > frac[best]) best = i;
        ++out[best]; frac[best] = -1.0f; ++total;
    }
    while (total > 255) {
        std::uint32_t best = 0u;
        for (std::uint32_t i = 1u; i < n; ++i) if (out[i] > 0u && frac[i] < frac[best]) best = i;
        if (out[best] == 0u) break;
        --out[best]; frac[best] = 2.0f; --total;
    }
    return out;
}

void PublishFoliageExclusionCorridor(const Kite::SDK::PluginBusService* bus,
                                     std::uint64_t owner,
                                     std::uint64_t sceneId,
                                     std::uint64_t sourceEntityId,
                                     float halfWidthMeters,
                                     float verticalClearanceMeters,
                                     const float worldMin3[3],
                                     const float worldMax3[3]) noexcept {
    if (!bus || !bus->PublishPluginEvent || owner == 0u || sceneId == 0u || sourceEntityId == 0u) return;
    Kite::SDK::Contracts::FoliageExclusionCorridorV1 evt{};
    evt.StructSize = sizeof(evt);
    evt.Version = Kite::SDK::Version;
    evt.SceneId = sceneId;
    evt.SourceEntityId = sourceEntityId;
    evt.HalfWidthMeters = std::max(0.0f, halfWidthMeters);
    evt.VerticalClearanceMeters = std::max(0.0f, verticalClearanceMeters);
    std::memcpy(evt.BoundsMin, worldMin3, sizeof(evt.BoundsMin));
    std::memcpy(evt.BoundsMax, worldMax3, sizeof(evt.BoundsMax));
    (void)bus->PublishPluginEvent(
        bus->User, owner, sceneId,
        Kite::SDK::Contracts::kFoliageExclusionCorridorTopic, &evt, sizeof(evt));
}

void ComputeWorldBoundsFromLocal(const Kite::SDK::Transform& t,
                                 const float localMin3[3],
                                 const float localMax3[3],
                                 float outWorldMin3[3],
                                 float outWorldMax3[3]) noexcept {
    outWorldMin3[0] = outWorldMin3[1] = outWorldMin3[2] = std::numeric_limits<float>::max();
    outWorldMax3[0] = outWorldMax3[1] = outWorldMax3[2] = std::numeric_limits<float>::lowest();
    for (int ix = 0; ix < 2; ++ix) {
        for (int iy = 0; iy < 2; ++iy) {
            for (int iz = 0; iz < 2; ++iz) {
                const float lc[3]{ix ? localMax3[0] : localMin3[0], iy ? localMax3[1] : localMin3[1], iz ? localMax3[2] : localMin3[2]};
                float wc[3]{};
                CarverTransformPoint(t, lc, wc);
                for (int a = 0; a < 3; ++a) {
                    outWorldMin3[a] = std::min(outWorldMin3[a], wc[a]);
                    outWorldMax3[a] = std::max(outWorldMax3[a], wc[a]);
                }
            }
        }
    }
}

void CaptureCarveEntityTransforms(const Kite::SDK::RuntimeServices* services,
                                  std::uint64_t owner,
                                  const NativeTerrain& terrain,
                                  std::uint64_t linkedEntityId,
                                  TerrainEditLayer& layer) noexcept {
    if (!services || !services->GetTransform || owner == 0u || terrain.SceneId == 0u) return;
    auto store = [](const Kite::SDK::Transform& xf, std::array<float, 10>& dst) {
        dst[0] = xf.Position[0]; dst[1] = xf.Position[1]; dst[2] = xf.Position[2];
        dst[3] = xf.Rotation[0]; dst[4] = xf.Rotation[1]; dst[5] = xf.Rotation[2]; dst[6] = xf.Rotation[3];
        dst[7] = xf.Scale[0];    dst[8] = xf.Scale[1];    dst[9] = xf.Scale[2];
    };
    Kite::SDK::Transform xf{};
    if (terrain.EntityId != 0u &&
        services->GetTransform(services->User, owner, {terrain.SceneId, terrain.EntityId}, &xf)) {
        layer.HasLastTerrainTransform = true;
        store(xf, layer.LastTerrainTransform);
    }
    if (linkedEntityId != 0u &&
        services->GetTransform(services->User, owner, {terrain.SceneId, linkedEntityId}, &xf)) {
        layer.HasLastSplineTransform = true;
        store(xf, layer.LastSplineTransform);
    }
}

namespace {

struct SplineSegment2DGrid {
    std::vector<Kite::SDK::Contracts::SplineSampleV1> Nodes;
    float OriginX = 0.0f;
    float OriginZ = 0.0f;
    float CellSize = 8.0f;
    std::uint32_t GridW = 1u;
    std::uint32_t GridH = 1u;
    std::vector<std::uint32_t> CellOffsets;
    std::vector<std::uint32_t> CellSegIndices;

    void Build(std::vector<Kite::SDK::Contracts::SplineSampleV1>&& nodes,
               float minX, float maxX, float minZ, float maxZ, float reach) {
        Nodes = std::move(nodes);
        const std::uint32_t segCount = (Nodes.size() > 1u) ? static_cast<std::uint32_t>(Nodes.size() - 1u) : 0u;
        OriginX = minX;
        OriginZ = minZ;
        const float spanX = std::max(1.0f, maxX - minX);
        const float spanZ = std::max(1.0f, maxZ - minZ);
        CellSize = std::max(4.0f, reach * 0.75f);
        GridW = std::clamp(static_cast<std::uint32_t>(std::ceil(spanX / CellSize)), 1u, 64u);
        GridH = std::clamp(static_cast<std::uint32_t>(std::ceil(spanZ / CellSize)), 1u, 64u);
        CellSize = std::max({CellSize, spanX / static_cast<float>(GridW), spanZ / static_cast<float>(GridH)});

        const std::uint32_t totalCells = GridW * GridH;
        std::vector<std::uint32_t> counts(totalCells, 0u);
        auto forSegCells = [&](std::uint32_t sIdx, auto&& fn) {
            const auto& a = Nodes[sIdx];
            const auto& b = Nodes[sIdx + 1u];
            const float pad = std::max(0.25f, std::max(a.Width, b.Width) * 0.5f) + reach;
            const float sMinX = std::min(a.Position[0], b.Position[0]) - pad;
            const float sMaxX = std::max(a.Position[0], b.Position[0]) + pad;
            const float sMinZ = std::min(a.Position[2], b.Position[2]) - pad;
            const float sMaxZ = std::max(a.Position[2], b.Position[2]) + pad;
            const std::uint32_t x0 = static_cast<std::uint32_t>(std::clamp<int>(static_cast<int>(std::floor((sMinX - OriginX) / CellSize)), 0, static_cast<int>(GridW) - 1));
            const std::uint32_t x1 = static_cast<std::uint32_t>(std::clamp<int>(static_cast<int>(std::floor((sMaxX - OriginX) / CellSize)), 0, static_cast<int>(GridW) - 1));
            const std::uint32_t z0 = static_cast<std::uint32_t>(std::clamp<int>(static_cast<int>(std::floor((sMinZ - OriginZ) / CellSize)), 0, static_cast<int>(GridH) - 1));
            const std::uint32_t z1 = static_cast<std::uint32_t>(std::clamp<int>(static_cast<int>(std::floor((sMaxZ - OriginZ) / CellSize)), 0, static_cast<int>(GridH) - 1));
            for (std::uint32_t cz = z0; cz <= z1; ++cz) {
                for (std::uint32_t cx = x0; cx <= x1; ++cx) {
                    fn(cz * GridW + cx);
                }
            }
        };

        for (std::uint32_t i = 0u; i < segCount; ++i) {
            forSegCells(i, [&](std::uint32_t c) { ++counts[c]; });
        }
        CellOffsets.assign(totalCells + 1u, 0u);
        for (std::uint32_t c = 0u; c < totalCells; ++c) {
            CellOffsets[c + 1u] = CellOffsets[c] + counts[c];
        }
        CellSegIndices.resize(CellOffsets.back(), 0u);
        std::vector<std::uint32_t> writePos = CellOffsets;
        for (std::uint32_t i = 0u; i < segCount; ++i) {
            forSegCells(i, [&](std::uint32_t c) { CellSegIndices[writePos[c]++] = i; });
        }
    }

    bool HasSegmentsInWorldAABB(float wMinX, float wMaxX, float wMinZ, float wMaxZ) const noexcept {
        if (Nodes.size() < 2u || GridW == 0u || GridH == 0u) return false;
        const int gx0 = static_cast<int>(std::floor((wMinX - OriginX) / CellSize));
        const int gx1 = static_cast<int>(std::floor((wMaxX - OriginX) / CellSize));
        const int gz0 = static_cast<int>(std::floor((wMinZ - OriginZ) / CellSize));
        const int gz1 = static_cast<int>(std::floor((wMaxZ - OriginZ) / CellSize));
        if (gx1 < 0 || gz1 < 0 || gx0 >= static_cast<int>(GridW) || gz0 >= static_cast<int>(GridH)) {
            return false;
        }
        const std::uint32_t cx0 = static_cast<std::uint32_t>(std::max(0, gx0));
        const std::uint32_t cx1 = static_cast<std::uint32_t>(std::min<int>(static_cast<int>(GridW) - 1, gx1));
        const std::uint32_t cz0 = static_cast<std::uint32_t>(std::max(0, gz0));
        const std::uint32_t cz1 = static_cast<std::uint32_t>(std::min<int>(static_cast<int>(GridH) - 1, gz1));
        for (std::uint32_t gz = cz0; gz <= cz1; ++gz) {
            const std::uint32_t row = gz * GridW;
            for (std::uint32_t gx = cx0; gx <= cx1; ++gx) {
                if (CellOffsets[row + gx] < CellOffsets[row + gx + 1u]) return true;
            }
        }
        return false;
    }

    bool QueryClosest(float wx, float wz,
                      float& outX, float& outY, float& outZ,
                      float& outWidth, float outRight[3],
                      float& outDistXZ, float& outSignedLat) const noexcept {
        if (Nodes.size() < 2u || GridW == 0u || GridH == 0u) return false;
        const int gx = static_cast<int>(std::floor((wx - OriginX) / CellSize));
        const int gz = static_cast<int>(std::floor((wz - OriginZ) / CellSize));
        if (gx < 0 || gz < 0 || gx >= static_cast<int>(GridW) || gz >= static_cast<int>(GridH)) {
            return false;
        }
        const std::uint32_t cellIdx = static_cast<std::uint32_t>(gz) * GridW + static_cast<std::uint32_t>(gx);
        const std::uint32_t begin = CellOffsets[cellIdx];
        const std::uint32_t end = CellOffsets[cellIdx + 1u];
        if (begin >= end) return false;

        float bestDistSq = std::numeric_limits<float>::max();
        std::uint32_t bestSeg = 0u;
        float bestT = 0.0f;
        for (std::uint32_t idx = begin; idx < end; ++idx) {
            const std::uint32_t sIdx = CellSegIndices[idx];
            const auto& a = Nodes[sIdx];
            const auto& b = Nodes[sIdx + 1u];
            const float abx = b.Position[0] - a.Position[0];
            const float abz = b.Position[2] - a.Position[2];
            const float apx = wx - a.Position[0];
            const float apz = wz - a.Position[2];
            const float lenSq = abx * abx + abz * abz;
            const float t = (lenSq > 1e-8f) ? std::clamp((apx * abx + apz * abz) / lenSq, 0.0f, 1.0f) : 0.0f;
            const float qx = a.Position[0] + abx * t;
            const float qz = a.Position[2] + abz * t;
            const float dSq = (wx - qx) * (wx - qx) + (wz - qz) * (wz - qz);
            if (dSq < bestDistSq) {
                bestDistSq = dSq;
                bestSeg = sIdx;
                bestT = t;
            }
        }
        const auto& a = Nodes[bestSeg];
        const auto& b = Nodes[bestSeg + 1u];
        outX = a.Position[0] + (b.Position[0] - a.Position[0]) * bestT;
        outY = a.Position[1] + (b.Position[1] - a.Position[1]) * bestT;
        outZ = a.Position[2] + (b.Position[2] - a.Position[2]) * bestT;
        outWidth = a.Width + (b.Width - a.Width) * bestT;
        outRight[0] = a.Right[0] + (b.Right[0] - a.Right[0]) * bestT;
        outRight[1] = a.Right[1] + (b.Right[1] - a.Right[1]) * bestT;
        outRight[2] = a.Right[2] + (b.Right[2] - a.Right[2]) * bestT;
        outDistXZ = std::sqrt(bestDistSq);
        const float rLen = std::hypot(outRight[0], outRight[2]);
        outSignedLat = (rLen > 1e-5f) ? (((wx - outX) * outRight[0] + (wz - outZ) * outRight[2]) / rLen) : outDistXZ;
        return true;
    }
};

void ComputeLocalGridBoundsFromWorldAABB(const Kite::SDK::Transform& xf,
                                         const NativeTerrain& terrain,
                                         float wMinX, float wMaxX,
                                         float wMinY, float wMaxY,
                                         float wMinZ, float wMaxZ,
                                         std::uint32_t& outMinVx, std::uint32_t& outMaxVx,
                                         std::uint32_t& outMinVz, std::uint32_t& outMaxVz) noexcept {
    float lMinX = std::numeric_limits<float>::max(), lMaxX = std::numeric_limits<float>::lowest();
    float lMinZ = std::numeric_limits<float>::max(), lMaxZ = std::numeric_limits<float>::lowest();
    for (int ix = 0; ix < 2; ++ix) {
        for (int iy = 0; iy < 2; ++iy) {
            for (int iz = 0; iz < 2; ++iz) {
                const float wc[3]{ix ? wMaxX : wMinX, iy ? wMaxY : wMinY, iz ? wMaxZ : wMinZ};
                float lc[3]{};
                CarverWorldToLocal(xf, wc, lc);
                lMinX = std::min(lMinX, lc[0]);
                lMaxX = std::max(lMaxX, lc[0]);
                lMinZ = std::min(lMinZ, lc[2]);
                lMaxZ = std::max(lMaxZ, lc[2]);
            }
        }
    }
    const float invSp = (terrain.Spacing > 1e-5f) ? (1.0f / terrain.Spacing) : 1.0f;
    outMinVx = static_cast<std::uint32_t>(std::clamp<int>(static_cast<int>(std::floor(lMinX * invSp)) - 1, 0, static_cast<int>(terrain.Width) - 1));
    outMaxVx = static_cast<std::uint32_t>(std::clamp<int>(static_cast<int>(std::ceil(lMaxX * invSp)) + 1, 0, static_cast<int>(terrain.Width) - 1));
    outMinVz = static_cast<std::uint32_t>(std::clamp<int>(static_cast<int>(std::floor(lMinZ * invSp)) - 1, 0, static_cast<int>(terrain.Depth) - 1));
    outMaxVz = static_cast<std::uint32_t>(std::clamp<int>(static_cast<int>(std::ceil(lMaxZ * invSp)) + 1, 0, static_cast<int>(terrain.Depth) - 1));
}

} // namespace

bool PopulateSplineLayerTiles(const Kite::SDK::RuntimeServices* services,
                              const Kite::SDK::Contracts::SplineCurveInterfaceV1* splineApi,
                              std::uint64_t owner,
                              NativeTerrain& terrain,
                              std::uint64_t targetSpline,
                              TerrainEditLayer& layer,
                              float outLocalMin3[3],
                              float outLocalMax3[3],
                              std::uint32_t& outModMask,
                              std::vector<SplineCarveHoleDelta>* outHoleDeltas) {
    outModMask = 0u;
    outLocalMin3[0] = outLocalMin3[1] = outLocalMin3[2] = std::numeric_limits<float>::max();
    outLocalMax3[0] = outLocalMax3[1] = outLocalMax3[2] = std::numeric_limits<float>::lowest();
    if (outHoleDeltas) outHoleDeltas->clear();

    layer.HeightTiles.clear();
    layer.SplatTiles.clear();

    float totalLength = 0.0f;
    if (!splineApi || !splineApi->GetTotalLength || !splineApi->SampleAtDistance ||
        !splineApi->GetTotalLength(splineApi->User, terrain.SceneId, targetSpline, &totalLength) ||
        totalLength <= 1e-4f) {
        return false;
    }

    const float stepDist = std::clamp(totalLength / 128.0f, 0.75f, 2.0f);
    const std::uint32_t numSamples = std::clamp(
        static_cast<std::uint32_t>(std::ceil(totalLength / stepDist)) + 1u, 2u, 512u);
    std::vector<Kite::SDK::Contracts::SplineSampleV1> samples;
    samples.reserve(numSamples);

    float maxHalfWidth = 0.0f;
    float cMinX = std::numeric_limits<float>::max(), cMaxX = std::numeric_limits<float>::lowest();
    float cMinY = std::numeric_limits<float>::max(), cMaxY = std::numeric_limits<float>::lowest();
    float cMinZ = std::numeric_limits<float>::max(), cMaxZ = std::numeric_limits<float>::lowest();

    for (std::uint32_t i = 0u; i < numSamples; ++i) {
        const float d = (i + 1u == numSamples) ? totalLength : (static_cast<float>(i) / static_cast<float>(numSamples - 1u)) * totalLength;
        Kite::SDK::Contracts::SplineSampleV1 s{};
        s.StructSize = sizeof(s);
        s.Version = Kite::SDK::Version;
        if (splineApi->SampleAtDistance(splineApi->User, terrain.SceneId, targetSpline, d, &s) && s.Valid != 0u) {
            samples.push_back(s);
            maxHalfWidth = std::max(maxHalfWidth, std::max(0.25f, s.Width * 0.5f));
            cMinX = std::min(cMinX, s.Position[0]); cMaxX = std::max(cMaxX, s.Position[0]);
            cMinY = std::min(cMinY, s.Position[1]); cMaxY = std::max(cMaxY, s.Position[1]);
            cMinZ = std::min(cMinZ, s.Position[2]); cMaxZ = std::max(cMaxZ, s.Position[2]);
        }
    }
    if (samples.size() < 2u) return false;

    const auto mode = static_cast<SplineCarveMode>(std::min<std::uint8_t>(layer.CarveMode, 4u));
    const float outerMargin = (mode == SplineCarveMode::RiverChannel)
        ? std::max(0.25f, layer.CarveRiverBankSlope)
        : std::max(0.0f, layer.CarveEmbankmentWidth);
    const float reach = maxHalfWidth + outerMargin;
    cMinX -= reach; cMaxX += reach;
    cMinZ -= reach; cMaxZ += reach;

    Kite::SDK::Transform xf{{0.0f, 0.0f, 0.0f}, {1.0f, 0.0f, 0.0f, 0.0f}, {1.0f, 1.0f, 1.0f}};
    if (services && services->GetTransform && terrain.EntityId != 0u) {
        (void)services->GetTransform(services->User, owner, {terrain.SceneId, terrain.EntityId}, &xf);
    }
    const float wMinY = std::min(cMinY - layer.CarveRiverDepth - layer.CarveBridgeClearance - 20.0f,
                                 xf.Position[1] + terrain.Elevation + terrain.MinHeight - 20.0f);
    const float wMaxY = std::max(cMaxY + 20.0f,
                                 xf.Position[1] + terrain.Elevation + terrain.MaxHeight + 20.0f);

    std::uint32_t minVx = 0u, maxVx = 0u, minVz = 0u, maxVz = 0u;
    ComputeLocalGridBoundsFromWorldAABB(xf, terrain, cMinX, cMaxX, wMinY, wMaxY, cMinZ, cMaxZ,
                                        minVx, maxVx, minVz, maxVz);

    SplineSegment2DGrid grid{};
    grid.Build(std::move(samples), cMinX, cMaxX, cMinZ, cMaxZ, outerMargin + 0.5f);

    const std::uint32_t step = (terrain.ChunkSize > 1u) ? (terrain.ChunkSize - 1u) : 1u;
    const std::uint32_t cxCount = terrain.ChunksX();
    const std::uint32_t czCount = terrain.ChunksZ();
    const std::uint32_t minCx = (cxCount > 0u) ? std::min(minVx / step, cxCount - 1u) : 0u;
    const std::uint32_t maxCx = (cxCount > 0u) ? std::min(maxVx / step, cxCount - 1u) : 0u;
    const std::uint32_t minCz = (czCount > 0u) ? std::min(minVz / step, czCount - 1u) : 0u;
    const std::uint32_t maxCz = (czCount > 0u) ? std::min(maxVz / step, czCount - 1u) : 0u;

    struct ActiveChunkSpan {
        std::uint32_t CX = 0u;
        std::uint32_t CZ = 0u;
        std::uint32_t ChunkIdx = 0u;
        std::uint32_t StartX = 0u;
        std::uint32_t EndX = 0u;
        std::uint32_t StartZ = 0u;
        std::uint32_t EndZ = 0u;
    };
    std::vector<ActiveChunkSpan> activeChunks;
    activeChunks.reserve(static_cast<std::size_t>(maxCx - minCx + 1u) * (maxCz - minCz + 1u));
    const float reachPad = reach + terrain.Spacing * 2.0f;
    for (std::uint32_t cz = minCz; cz <= maxCz && cz < czCount; ++cz) {
        const std::uint32_t sZ = cz * step;
        const std::uint32_t eZ = std::min((cz + 1u) * step, terrain.Depth - 1u);
        for (std::uint32_t cx = minCx; cx <= maxCx && cx < cxCount; ++cx) {
            const std::uint32_t sX = cx * step;
            const std::uint32_t eX = std::min((cx + 1u) * step, terrain.Width - 1u);
            float wMinX = std::numeric_limits<float>::max(), wMaxX = std::numeric_limits<float>::lowest();
            float wMinZ = std::numeric_limits<float>::max(), wMaxZ = std::numeric_limits<float>::lowest();
            for (int iz = 0; iz < 2; ++iz) {
                for (int ix = 0; ix < 2; ++ix) {
                    const float lc[3]{static_cast<float>(ix ? eX : sX) * terrain.Spacing, terrain.Elevation,
                                      static_cast<float>(iz ? eZ : sZ) * terrain.Spacing};
                    float wc[3]{};
                    CarverTransformPoint(xf, lc, wc);
                    wMinX = std::min(wMinX, wc[0]); wMaxX = std::max(wMaxX, wc[0]);
                    wMinZ = std::min(wMinZ, wc[2]); wMaxZ = std::max(wMaxZ, wc[2]);
                }
            }
            if (grid.HasSegmentsInWorldAABB(wMinX - reachPad, wMaxX + reachPad, wMinZ - reachPad, wMaxZ + reachPad)) {
                activeChunks.push_back(ActiveChunkSpan{cx, cz, cz * cxCount + cx, sX, eX, sZ, eZ});
            }
        }
    }

    bool anyWritten = false;
    const auto& baseHeights = (terrain.LayerStack.Initialized &&
                               terrain.LayerStack.BaseHeights.size() == terrain.Heights.size())
        ? terrain.LayerStack.BaseHeights
        : terrain.Heights;
    const std::size_t chunkHeightVerts = static_cast<std::size_t>(terrain.ChunkSize) * terrain.ChunkSize;

    for (const auto& ac : activeChunks) {
        const std::uint32_t vx0 = std::max(ac.StartX, minVx);
        const std::uint32_t vx1 = std::min(ac.EndX, maxVx);
        const std::uint32_t vz0 = std::max(ac.StartZ, minVz);
        const std::uint32_t vz1 = std::min(ac.EndZ, maxVz);
        TerrainChunkHeightTile* tile = nullptr;

        for (std::uint32_t z = vz0; z <= vz1; ++z) {
            const float lz = static_cast<float>(z) * terrain.Spacing;
            const std::uint32_t lRow = (z - ac.StartZ) * terrain.ChunkSize;
            for (std::uint32_t x = vx0; x <= vx1; ++x) {
                const float lx = static_cast<float>(x) * terrain.Spacing;
                const std::size_t idx = static_cast<std::size_t>(z) * terrain.Width + x;
                const float baseH = baseHeights[idx];
                const float localPt[3]{lx, terrain.Elevation + baseH, lz};
                float worldPt[3]{};
                CarverTransformPoint(xf, localPt, worldPt);

                float sx = 0.0f, sy = 0.0f, sz = 0.0f, sWidth = 0.0f, distXZ = 0.0f, signedLat = 0.0f;
                float sRight[3]{1.0f, 0.0f, 0.0f};
                if (!grid.QueryClosest(worldPt[0], worldPt[2], sx, sy, sz, sWidth, sRight, distXZ, signedLat)) {
                    continue;
                }

                const float halfRoad = std::max(0.25f, sWidth * 0.5f);
                if (distXZ > halfRoad + outerMargin) continue;

                float blend = 1.0f;
                if (distXZ > halfRoad) {
                    if (outerMargin <= 1e-4f) continue;
                    const float t = std::clamp((distXZ - halfRoad) / outerMargin, 0.0f, 1.0f);
                    blend = 0.5f * (1.0f + std::cos(t * 3.14159265359f));
                }
                const std::uint8_t maskU8 = static_cast<std::uint8_t>(std::clamp(std::llround(blend * 255.0f), 0ll, 255ll));
                if (maskU8 == 0u) continue;

                const float bankOffset = std::clamp(signedLat, -halfRoad, halfRoad) * sRight[1];
                float targetWorldY = sy + layer.CarveHeightOffset + bankOffset;
                if (mode == SplineCarveMode::RiverChannel && distXZ <= halfRoad) {
                    const float u = distXZ / halfRoad;
                    const float bed = (u <= 0.55f) ? 1.0f : 0.5f * (1.0f + std::cos(((u - 0.55f) / 0.45f) * 3.14159265359f));
                    targetWorldY -= std::max(0.1f, layer.CarveRiverDepth) * bed;
                }

                const float targetWorldPt[3]{worldPt[0], targetWorldY, worldPt[2]};
                float targetLocalPt[3]{};
                CarverWorldToLocal(xf, targetWorldPt, targetLocalPt);
                float targetLocalH = targetLocalPt[1] - terrain.Elevation;

                if (mode == SplineCarveMode::RaiseOnly && targetLocalH <= baseH) continue;
                if (mode == SplineCarveMode::LowerOnly && targetLocalH >= baseH) continue;
                if (mode == SplineCarveMode::BridgeClearance) {
                    const float clearanceLocalH = targetLocalH - std::max(0.5f, layer.CarveBridgeClearance);
                    if (baseH <= clearanceLocalH) continue;
                    targetLocalH = clearanceLocalH;
                }

                if (!tile) {
                    auto& ref = layer.HeightTiles[ac.ChunkIdx];
                    if (ref.Values.size() != chunkHeightVerts) {
                        ref.ChunkIndex = ac.ChunkIdx;
                        ref.Values.assign(chunkHeightVerts, 0.0f);
                        ref.Masks.assign(chunkHeightVerts, 0u);
                    }
                    tile = &ref;
                }
                const std::size_t lIdx = static_cast<std::size_t>(lRow + (x - ac.StartX));
                tile->Values[lIdx] = targetLocalH;
                tile->Masks[lIdx] = maskU8;

                outModMask |= 0x3u;
                CarverExpandBounds3(outLocalMin3, outLocalMax3,
                                    lx - terrain.Spacing, terrain.Elevation + std::min(baseH, targetLocalH), lz - terrain.Spacing,
                                    lx + terrain.Spacing, terrain.Elevation + std::max(baseH, targetLocalH), lz + terrain.Spacing);
                anyWritten = true;
            }
        }
    }

    if (mode == SplineCarveMode::BridgeClearance && layer.CarvePunchTunnelPortals &&
        terrain.Width > 1u && terrain.Depth > 1u && !terrain.HoleQuads.empty()) {
        for (const auto& ac : activeChunks) {
            const std::uint32_t qMinX = std::max(ac.StartX, std::min(minVx, terrain.Width - 2u));
            const std::uint32_t qMaxX = std::min(ac.EndX > 0u ? ac.EndX - 1u : 0u, std::min(maxVx, terrain.Width - 2u));
            const std::uint32_t qMinZ = std::max(ac.StartZ, std::min(minVz, terrain.Depth - 2u));
            const std::uint32_t qMaxZ = std::min(ac.EndZ > 0u ? ac.EndZ - 1u : 0u, std::min(maxVz, terrain.Depth - 2u));
            for (std::uint32_t qz = qMinZ; qz <= qMaxZ; ++qz) {
                const float czL = (static_cast<float>(qz) + 0.5f) * terrain.Spacing;
                for (std::uint32_t qx = qMinX; qx <= qMaxX; ++qx) {
                    const float cxL = (static_cast<float>(qx) + 0.5f) * terrain.Spacing;
                    const std::size_t hIdx = static_cast<std::size_t>(qz) * terrain.Width + qx;
                    const float qBaseH = (hIdx < baseHeights.size()) ? baseHeights[hIdx] : 0.0f;
                    const float localPt[3]{cxL, terrain.Elevation + qBaseH, czL};
                    float worldPt[3]{};
                    CarverTransformPoint(xf, localPt, worldPt);

                    float sx = 0.0f, sy = 0.0f, sz = 0.0f, sWidth = 0.0f, distXZ = 0.0f, signedLat = 0.0f;
                    float sRight[3]{};
                    if (!grid.QueryClosest(worldPt[0], worldPt[2], sx, sy, sz, sWidth, sRight, distXZ, signedLat)) continue;
                    const float halfRoad = std::max(0.25f, sWidth * 0.5f);
                    if (distXZ > halfRoad) continue;
                    const float portalTargetW[3]{worldPt[0], sy + layer.CarveHeightOffset, worldPt[2]};
                    float portalLocal[3]{};
                    CarverWorldToLocal(xf, portalTargetW, portalLocal);
                    if (qBaseH > (portalLocal[1] - terrain.Elevation) + 1.5f) {
                        const std::size_t qIdx = static_cast<std::size_t>(qz) * (terrain.Width - 1u) + qx;
                        if (qIdx < terrain.HoleQuads.size() && terrain.HoleQuads[qIdx] == 0u) {
                            terrain.HoleQuads[qIdx] = 1u;
                            if (outHoleDeltas) outHoleDeltas->push_back(SplineCarveHoleDelta{qx, qz, 0u, 1u});
                            if (ac.ChunkIdx < terrain.Chunks.size()) terrain.Chunks[ac.ChunkIdx].DirtyFlags |= (0x2u | (0x2u << 3u));
                            outModMask |= 0x2u;
                            CarverExpandBounds3(outLocalMin3, outLocalMax3,
                                                cxL - terrain.Spacing, terrain.Elevation + qBaseH - 2.0f, czL - terrain.Spacing,
                                                cxL + terrain.Spacing, terrain.Elevation + qBaseH + 2.0f, czL + terrain.Spacing);
                            anyWritten = true;
                        }
                    }
                }
            }
        }
    }

    const bool hasRoadLayer = (layer.CarveRoadLayerIndex >= 0 &&
        static_cast<std::uint32_t>(layer.CarveRoadLayerIndex) < terrain.Layers.size());
    const bool hasBankLayer = (mode == SplineCarveMode::RiverChannel && layer.CarveBankLayerIndex >= 0 &&
        static_cast<std::uint32_t>(layer.CarveBankLayerIndex) < terrain.Layers.size());
    if (hasRoadLayer || hasBankLayer) {
        terrain.LayerStack.EnsureBaseSplatsCaptured(terrain);
        const std::uint32_t activeLayers = static_cast<std::uint32_t>(std::min<std::size_t>(terrain.Layers.size(), 8u));
        std::array<std::uint8_t, 8> roadWeights{};
        if (hasRoadLayer) {
            std::array<float, 8> fw{};
            fw[static_cast<std::uint32_t>(layer.CarveRoadLayerIndex)] = 1.0f;
            roadWeights = CarverQuantizeWeights(fw, activeLayers);
        }
        std::array<std::uint8_t, 8> bankWeights{};
        if (hasBankLayer) {
            std::array<float, 8> bw{};
            bw[static_cast<std::uint32_t>(layer.CarveBankLayerIndex)] = 1.0f;
            bankWeights = CarverQuantizeWeights(bw, activeLayers);
        }

        const std::uint32_t res = terrain.SplatResolutionPerChunk;
        const std::size_t pxTotal = static_cast<std::size_t>(res) * res;

        for (const auto& ac : activeChunks) {
            const float cMinX = static_cast<float>(ac.StartX) * terrain.Spacing;
            const float cMinZ = static_cast<float>(ac.StartZ) * terrain.Spacing;
            const float spanX = static_cast<float>(std::max(1u, ac.EndX - ac.StartX)) * terrain.Spacing;
            const float spanZ = static_cast<float>(std::max(1u, ac.EndZ - ac.StartZ)) * terrain.Spacing;
            TerrainChunkSplatTile* stile = nullptr;

            for (std::uint32_t py = 0u; py < res; ++py) {
                const float lz = cMinZ + (static_cast<float>(py) / static_cast<float>(std::max(1u, res - 1u))) * spanZ;
                for (std::uint32_t px = 0u; px < res; ++px) {
                    const float lx = cMinX + (static_cast<float>(px) / static_cast<float>(std::max(1u, res - 1u))) * spanX;
                    const float localPt[3]{lx, terrain.Elevation, lz};
                    float worldPt[3]{};
                    CarverTransformPoint(xf, localPt, worldPt);

                    float sx = 0.0f, sy = 0.0f, sz = 0.0f, sWidth = 0.0f, distXZ = 0.0f, signedLat = 0.0f;
                    float sRight[3]{};
                    if (!grid.QueryClosest(worldPt[0], worldPt[2], sx, sy, sz, sWidth, sRight, distXZ, signedLat)) continue;

                    const float halfRoad = std::max(0.25f, sWidth * 0.5f);
                    const float paintFalloff = (mode == SplineCarveMode::RiverChannel)
                        ? outerMargin
                        : std::max(0.25f, outerMargin * 0.5f);
                    if (distXZ > halfRoad + paintFalloff) continue;

                    const std::uint8_t* weightsPtr = nullptr;
                    float alpha = 1.0f;
                    if (mode == SplineCarveMode::RiverChannel && hasBankLayer && distXZ > halfRoad * 0.9f) {
                        weightsPtr = bankWeights.data();
                        const float bankSpan = std::max(0.25f, halfRoad * 0.1f + paintFalloff);
                        const float t = std::clamp((distXZ - halfRoad * 0.9f) / bankSpan, 0.0f, 1.0f);
                        alpha = 0.5f * (1.0f + std::cos(t * 3.14159265359f));
                    } else if (hasRoadLayer) {
                        weightsPtr = roadWeights.data();
                        if (distXZ > halfRoad) {
                            const float t = std::clamp((distXZ - halfRoad) / paintFalloff, 0.0f, 1.0f);
                            alpha = 0.5f * (1.0f + std::cos(t * 3.14159265359f));
                        }
                    } else {
                        continue;
                    }

                    const std::uint8_t maskU8 = static_cast<std::uint8_t>(std::clamp(std::llround(alpha * 255.0f), 0ll, 255ll));
                    if (maskU8 == 0u) continue;
                    if (!stile) {
                        auto& sref = layer.SplatTiles[ac.ChunkIdx];
                        if (sref.TargetWeights8.size() != pxTotal * 8u || sref.Mask.size() != pxTotal) {
                            sref.ChunkIndex = ac.ChunkIdx;
                            sref.TargetWeights8.assign(pxTotal * 8u, 0u);
                            sref.Mask.assign(pxTotal, 0u);
                        }
                        stile = &sref;
                    }
                    const std::size_t pIdx = static_cast<std::size_t>(py) * res + px;
                    std::memcpy(&stile->TargetWeights8[pIdx * 8u], weightsPtr, 8u);
                    stile->Mask[pIdx] = maskU8;

                    outModMask |= 0x4u;
                    CarverExpandBounds3(outLocalMin3, outLocalMax3,
                                        lx - terrain.Spacing, terrain.Elevation - 1.0f, lz - terrain.Spacing,
                                        lx + terrain.Spacing, terrain.Elevation + 1.0f, lz + terrain.Spacing);
                    anyWritten = true;
                }
            }
        }
    }

    return anyWritten;
}

} // namespace KiteTerrain::detail

namespace KiteTerrain {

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

    if (!HoleDeltas.empty() && terrain.Width > 1u && terrain.Depth > 1u && !terrain.HoleQuads.empty()) {
        const std::uint32_t cStep = (terrain.ChunkSize > 1u) ? (terrain.ChunkSize - 1u) : 1u;
        const std::uint32_t cxCount = terrain.ChunksX();
        for (const auto& hd : HoleDeltas) {
            const std::size_t qIdx = static_cast<std::size_t>(hd.QZ) * (terrain.Width - 1u) + hd.QX;
            if (qIdx < terrain.HoleQuads.size()) {
                terrain.HoleQuads[qIdx] = redo ? hd.NewHole : hd.OldHole;
                const std::uint32_t cIdx = (hd.QZ / cStep) * cxCount + (hd.QX / cStep);
                if (cIdx < terrain.Chunks.size()) terrain.Chunks[cIdx].DirtyFlags |= (0x2u | (0x2u << 3u));
            }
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
            bus->User, owner, Kite::SDK::Contracts::kSplineCurveInterfaceV1,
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
            layerName.c_str(), TerrainEditLayerKind::SplineCarve, TerrainLayerBlendMode::Alpha, 1.0f, targetSpline);
        layer = terrain.LayerStack.FindLayer(id);
    }
    if (!layer) return false;

    layer->CarveEmbankmentWidth = settings.EmbankmentWidth;
    layer->CarveRoadLayerIndex = settings.RoadLayerIndex;
    layer->CarveHeightOffset = settings.HeightOffset;
    layer->CarveMode = static_cast<std::uint8_t>(settings.Mode);
    layer->CarveBankLayerIndex = settings.BankLayerIndex;
    layer->CarveRiverDepth = settings.RiverDepthMeters;
    layer->CarveRiverBankSlope = settings.RiverBankSlopeWidth;
    layer->CarveBridgeClearance = settings.BridgeClearanceMeters;
    layer->CarvePunchTunnelPortals = settings.PunchTunnelPortals;
    layer->CarveFoliageMargin = settings.FoliageExclusionExtraMargin;

    if (!detail::PopulateSplineLayerTiles(services, splineApi, owner, terrain, targetSpline, *layer,
                                          outSnapshot.BoundsMin, outSnapshot.BoundsMax,
                                          outSnapshot.ModificationMask, &outSnapshot.HoleDeltas)) {
        if (createdNew) (void)terrain.LayerStack.RemoveLayer(layer->LayerId);
        else if (outSnapshot.HadBeforeLayer) *layer = outSnapshot.BeforeLayer;
        return false;
    }

    detail::CaptureCarveEntityTransforms(services, owner, terrain, targetSpline, *layer);

    std::vector<std::uint32_t> newAffected = terrain.LayerStack.CollectLayerAffectedChunks(terrain, *layer);
    std::unordered_set<std::uint32_t> unionSet(oldAffected.begin(), oldAffected.end());
    unionSet.insert(newAffected.begin(), newAffected.end());
    outSnapshot.AffectedChunks.assign(unionSet.begin(), unionSet.end());
    std::sort(outSnapshot.AffectedChunks.begin(), outSnapshot.AffectedChunks.end());

    outSnapshot.HasAfterLayer = true;
    outSnapshot.AfterLayer = *layer;
    terrain.LayerStack.RecompositeChunks(terrain, outSnapshot.AffectedChunks);

    Kite::SDK::Transform tXf{{0, 0, 0}, {1, 0, 0, 0}, {1, 1, 1}};
    if (services->GetTransform && terrain.EntityId != 0u) {
        (void)services->GetTransform(services->User, owner, {terrain.SceneId, terrain.EntityId}, &tXf);
    }
    float wMin[3]{}, wMax[3]{};
    detail::ComputeWorldBoundsFromLocal(tXf, outSnapshot.BoundsMin, outSnapshot.BoundsMax, wMin, wMax);
    const float exclMargin = (settings.Mode == SplineCarveMode::RiverChannel)
        ? (std::max(settings.RiverBankSlopeWidth, settings.EmbankmentWidth) + settings.FoliageExclusionExtraMargin)
        : (settings.EmbankmentWidth + settings.FoliageExclusionExtraMargin);
    float totalLen = 0.0f;
    float roadW = 4.0f;
    if (splineApi->GetTotalLength(splineApi->User, terrain.SceneId, targetSpline, &totalLen) && totalLen > 0.0f) {
        Kite::SDK::Contracts::SplineSampleV1 sMid{};
        sMid.StructSize = sizeof(sMid);
        sMid.Version = Kite::SDK::Version;
        if (splineApi->SampleAtDistance(splineApi->User, terrain.SceneId, targetSpline, totalLen * 0.5f, &sMid) && sMid.Valid) {
            roadW = std::max(0.5f, sMid.Width);
        }
    }
    detail::PublishFoliageExclusionCorridor(
        bus, owner, terrain.SceneId, targetSpline,
        roadW * 0.5f + exclMargin,
        (settings.Mode == SplineCarveMode::BridgeClearance) ? settings.BridgeClearanceMeters : 10.0f,
        wMin, wMax);
    return !outSnapshot.IsEmpty();
}

} // namespace KiteTerrain
