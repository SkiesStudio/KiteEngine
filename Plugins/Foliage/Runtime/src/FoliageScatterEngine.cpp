#include <KiteFoliage/FoliageScatterEngine.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <unordered_map>

namespace KiteFoliage {
namespace {

constexpr float kPi = 3.14159265358979323846f;
constexpr float kTwoPi = 6.28318530717958647692f;
constexpr float kRadToDeg = 180.0f / kPi;

struct SplitMix64 {
    std::uint64_t State = 0x9E3779B97F4A7C15ull;

    std::uint64_t NextU64() noexcept {
        State += 0x9E3779B97F4A7C15ull;
        std::uint64_t z = State;
        z = (z ^ (z >> 30u)) * 0xBF58476D1CE4E5B9ull;
        z = (z ^ (z >> 27u)) * 0x94D049BB133111EBull;
        return z ^ (z >> 31u);
    }

    std::uint32_t NextU32() noexcept {
        return static_cast<std::uint32_t>(NextU64() >> 32u);
    }

    float NextFloat01() noexcept {
        return static_cast<float>((NextU64() >> 40u)) * (1.0f / 16777216.0f);
    }
};

std::uint64_t HashStringFNV(const std::string& s) noexcept {
    std::uint64_t h = 14695981039346656037ull;
    for (unsigned char c : s) {
        h ^= static_cast<std::uint64_t>(c);
        h *= 1099511628211ull;
    }
    return h;
}

void BuildInstanceTransformRows(float x,
                                float y,
                                float z,
                                float normalX,
                                float normalY,
                                float normalZ,
                                float alignBlend,
                                float yawRad,
                                float uniformScale,
                                Kite::SDK::FoliageInstancePOD& outPod) {
    // Up vector blended between world +Y and terrain normal
    float ux = alignBlend * normalX;
    float uy = (1.0f - alignBlend) + alignBlend * normalY;
    float uz = alignBlend * normalZ;
    const float uLen = std::sqrt(ux * ux + uy * uy + uz * uz);
    if (uLen > 1e-5f) {
        ux /= uLen;
        uy /= uLen;
        uz /= uLen;
    } else {
        ux = 0.0f;
        uy = 1.0f;
        uz = 0.0f;
    }

    // Desired yaw forward vector in XZ plane, then orthonormalize against Up
    const float fx0 = std::cos(yawRad);
    const float fy0 = 0.0f;
    const float fz0 = std::sin(yawRad);
    // Right = normalize(Up x Fwd0) or Fwd0 x Up (right-handed Y-up: X = Fwd x Up? No, wait: keep right-handed basis det > 0)
    // With default Y-up (0,1,0) and Fwd=(cos, 0, sin): Right = cross((0,1,0), Fwd) = (sin, 0, -cos) -> or compute Z = Fwd
    float rx = uy * fz0 - uz * fy0;
    float ry = uz * fx0 - ux * fz0;
    float rz = ux * fy0 - uy * fx0;
    float rLen = std::sqrt(rx * rx + ry * ry + rz * rz);
    if (rLen < 1e-5f) {
        rx = 1.0f; ry = 0.0f; rz = 0.0f;
    } else {
        rx /= rLen; ry /= rLen; rz /= rLen;
    }
    // Fwd = cross(Right, Up) -> wait: if Up=(0,1,0), Fwd0=(0,0,1): Right=(1,0,0), cross(Up, Right) = (0,0,-1), cross(Right, Up) = (0,0,1)!
    const float fx = ry * uz - rz * uy;
    const float fy = rz * ux - rx * uz;
    const float fz = rx * uy - ry * ux;

    outPod.TransformRow0[0] = rx * uniformScale;
    outPod.TransformRow0[1] = ux * uniformScale;
    outPod.TransformRow0[2] = fx * uniformScale;
    outPod.TransformRow0[3] = x;

    outPod.TransformRow1[0] = ry * uniformScale;
    outPod.TransformRow1[1] = uy * uniformScale;
    outPod.TransformRow1[2] = fy * uniformScale;
    outPod.TransformRow1[3] = y;

    outPod.TransformRow2[0] = rz * uniformScale;
    outPod.TransformRow2[1] = uz * uniformScale;
    outPod.TransformRow2[2] = fz * uniformScale;
    outPod.TransformRow2[3] = z;
}

class SpatialExclusionGrid {
public:
    explicit SpatialExclusionGrid(float cellSize)
        : m_CellSize(std::max(0.5f, cellSize)) {}

    bool HasNeighborCloserThan(float x, float z, float minDist) const {
        if (minDist <= 0.0f) return false;
        const float minSq = minDist * minDist;
        const std::int32_t gx = static_cast<std::int32_t>(std::floor(x / m_CellSize));
        const std::int32_t gz = static_cast<std::int32_t>(std::floor(z / m_CellSize));
        const std::int32_t range = std::max<std::int32_t>(1, static_cast<std::int32_t>(std::ceil(minDist / m_CellSize)));

        for (std::int32_t dz = -range; dz <= range; ++dz) {
            for (std::int32_t dx = -range; dx <= range; ++dx) {
                const auto it = m_Buckets.find(Key(gx + dx, gz + dz));
                if (it == m_Buckets.end()) continue;
                for (const auto& pt : it->second) {
                    const float ex = pt.X - x;
                    const float ez = pt.Z - z;
                    const float effMin = std::max(minDist, pt.Radius);
                    if ((ex * ex + ez * ez) < (effMin * effMin) - 1e-4f) {
                        return true;
                    }
                    if ((ex * ex + ez * ez) < minSq - 1e-4f) {
                        return true;
                    }
                }
            }
        }
        return false;
    }

    void Insert(float x, float z, float radius) {
        const std::int32_t gx = static_cast<std::int32_t>(std::floor(x / m_CellSize));
        const std::int32_t gz = static_cast<std::int32_t>(std::floor(z / m_CellSize));
        m_Buckets[Key(gx, gz)].push_back({x, z, radius});
    }

private:
    struct Point {
        float X = 0.0f;
        float Z = 0.0f;
        float Radius = 0.0f;
    };

    static std::uint64_t Key(std::int32_t x, std::int32_t z) noexcept {
        return (static_cast<std::uint64_t>(static_cast<std::uint32_t>(x)) << 32u) |
               static_cast<std::uint64_t>(static_cast<std::uint32_t>(z));
    }

    float m_CellSize = 2.0f;
    std::unordered_map<std::uint64_t, std::vector<Point>> m_Buckets;
};

} // namespace

std::uint32_t FoliageScatterEngine::PackRGBA8(float r, float g, float b, float a) {
    const auto toByte = [](float v) -> std::uint32_t {
        return static_cast<std::uint32_t>(std::clamp(std::lround(v * 255.0f), 0l, 255l));
    };
    return (toByte(r)) | (toByte(g) << 8u) | (toByte(b) << 16u) | (toByte(a) << 24u);
}

ScatterEnvironmentContext FoliageScatterEngine::QueryEnvironmentFromSDK(
    const Kite::SDK::PluginBusService* bus,
    const Kite::SDK::WorldQueryService* worldQuery,
    std::uint64_t owner,
    std::uint64_t sceneId,
    float splineExclusionMargin,
    float junctionExclusionMargin) {
    ScatterEnvironmentContext ctx{};
    ctx.BusService = bus;
    ctx.WorldQuery = worldQuery;
    ctx.Owner = owner;
    ctx.SceneId = sceneId;
    ctx.SplineExclusionMargin = splineExclusionMargin;
    ctx.JunctionExclusionMargin = junctionExclusionMargin;

    if (bus && bus->QueryPluginInterface && owner != 0ull) {
        ctx.TerrainSurface = static_cast<const Kite::SDK::Contracts::TerrainSurfaceInterfaceV1*>(
            bus->QueryPluginInterface(
                bus->User, owner, Kite::SDK::Contracts::kTerrainSurfaceInterfaceV1,
                sizeof(Kite::SDK::Contracts::TerrainSurfaceInterfaceV1)));
        ctx.TerrainFlowmap = static_cast<const Kite::SDK::Contracts::TerrainFlowmapInterfaceV1*>(
            bus->QueryPluginInterface(
                bus->User, owner, Kite::SDK::Contracts::kTerrainFlowmapInterfaceV1,
                sizeof(Kite::SDK::Contracts::TerrainFlowmapInterfaceV1)));
        ctx.SplineCurve = static_cast<const Kite::SDK::Contracts::SplineCurveInterfaceV1*>(
            bus->QueryPluginInterface(
                bus->User, owner, Kite::SDK::Contracts::kSplineCurveInterfaceV1,
                sizeof(Kite::SDK::Contracts::SplineCurveInterfaceV1)));
        ctx.SplineJunction = static_cast<const Kite::SDK::Contracts::SplineJunctionInterfaceV1*>(
            bus->QueryPluginInterface(
                bus->User, owner, Kite::SDK::Contracts::kSplineJunctionInterfaceV1,
                sizeof(Kite::SDK::Contracts::SplineJunctionInterfaceV1)));

        if (ctx.SplineCurve && ctx.SplineCurve->ListSceneSplines && sceneId != 0ull) {
            std::vector<std::uint64_t> ids(256u, 0ull);
            const std::uint32_t count = ctx.SplineCurve->ListSceneSplines(
                ctx.SplineCurve->User, sceneId, ids.data(), static_cast<std::uint32_t>(ids.size()));
            ids.resize(std::min<std::uint32_t>(count, static_cast<std::uint32_t>(ids.size())));
            ctx.SceneSplineIds = std::move(ids);
        }

        if (ctx.SplineJunction && ctx.SplineJunction->ListSceneJunctions &&
            ctx.SplineJunction->GetJunctionFootprint && sceneId != 0ull) {
            std::vector<std::uint64_t> jIds(128u, 0ull);
            const std::uint32_t jCount = ctx.SplineJunction->ListSceneJunctions(
                ctx.SplineJunction->User, sceneId, jIds.data(), static_cast<std::uint32_t>(jIds.size()));
            const std::uint32_t clamped = std::min<std::uint32_t>(jCount, static_cast<std::uint32_t>(jIds.size()));
            for (std::uint32_t i = 0u; i < clamped; ++i) {
                Kite::SDK::Contracts::SplineJunctionFootprintV1 fp{};
                fp.StructSize = sizeof(fp);
                fp.Version = Kite::SDK::Version;
                if (ctx.SplineJunction->GetJunctionFootprint(ctx.SplineJunction->User, sceneId, jIds[i], &fp) && fp.Valid) {
                    ctx.JunctionFootprints.push_back(fp);
                }
            }
        }
    }
    return ctx;
}

bool FoliageScatterEngine::EvaluateWorldPoint(const ScatterEnvironmentContext& env,
                                              float worldX,
                                              float worldZ,
                                              ScatterGridSample& outSample) {
    outSample = ScatterGridSample{};
    if (env.TerrainSurface && env.TerrainSurface->SampleSurface && env.SceneId != 0ull) {
        Kite::SDK::Contracts::TerrainSurfaceSampleV1 ts{};
        ts.StructSize = sizeof(ts);
        ts.Version = Kite::SDK::Version;
        if (env.TerrainSurface->SampleSurface(env.TerrainSurface->User, env.SceneId, worldX, worldZ, &ts) &&
            ts.Found != 0u) {
            outSample.Valid = true;
            outSample.IsHole = (ts.IsHole != 0u);
            outSample.Height = ts.Height;
            std::copy_n(ts.Normal, 3, outSample.Normal);
            std::copy_n(ts.GroundAlbedoRGB, 3, outSample.GroundAlbedoRGB);
            std::copy_n(ts.LayerWeights, 4, outSample.LayerWeights);
        }
    } else if (env.WorldQuery && env.WorldQuery->SampleTerrainSurface && env.Owner != 0ull && env.SceneId != 0ull) {
        Kite::SDK::WorldTerrainSamplePOD ws{};
        ws.StructSize = sizeof(ws);
        ws.Version = Kite::SDK::Version;
        if (env.WorldQuery->SampleTerrainSurface(
                env.WorldQuery->User, env.Owner, env.SceneId, worldX, worldZ, &ws) == Kite::SDK::WorldQueryStatus::Ok &&
            ws.Valid != 0u) {
            outSample.Valid = true;
            outSample.IsHole = (ws.IsHole != 0u);
            outSample.Height = ws.Height;
            std::copy_n(ws.Normal, 3, outSample.Normal);
        }
    }

    if (!outSample.Valid) {
        if (!env.FallbackFlatIfNoTerrain) return false;
        outSample.Valid = true;
        outSample.Height = 0.0f;
    }

    if (env.TerrainFlowmap && env.TerrainFlowmap->SampleFlowmap && env.SceneId != 0ull) {
        Kite::SDK::Contracts::TerrainFlowmapSampleV1 fm{};
        fm.StructSize = sizeof(fm);
        fm.Version = Kite::SDK::Version;
        if (env.TerrainFlowmap->SampleFlowmap(env.TerrainFlowmap->User, env.SceneId, worldX, worldZ, &fm) &&
            fm.Found != 0u) {
            outSample.FlowWeight = fm.FlowWeight;
        }
    }

    // Spline road / water ribbon exclusion check
    if (env.SplineCurve && env.SplineCurve->ClosestPoint && env.SceneId != 0ull && !env.SceneSplineIds.empty()) {
        const float queryPos[3]{worldX, outSample.Height, worldZ};
        for (const std::uint64_t splineId : env.SceneSplineIds) {
            Kite::SDK::Contracts::SplineSampleV1 sp{};
            sp.StructSize = sizeof(sp);
            sp.Version = Kite::SDK::Version;
            if (env.SplineCurve->ClosestPoint(env.SplineCurve->User, env.SceneId, splineId, queryPos, &sp) &&
                sp.Valid != 0u) {
                const float dx = worldX - sp.Position[0];
                const float dz = worldZ - sp.Position[2];
                const float distXZ = std::sqrt(dx * dx + dz * dz);
                float halfCorridor = std::max(0.25f, sp.Width * 0.5f) + env.SplineExclusionMargin;
                for (const auto& cor : env.ExclusionCorridors) {
                    if (cor.SourceEntityId == splineId && cor.HalfWidthMeters > 0.0f) {
                        halfCorridor = std::max(halfCorridor, cor.HalfWidthMeters);
                    }
                }
                if (distXZ <= halfCorridor) {
                    outSample.ExcludedBySpline = true;
                    return true;
                }
            }
        }
    }

    // Junction footprint exclusion check (preserves Roundabout inner islands)
    for (const auto& fp : env.JunctionFootprints) {
        const float dx = worldX - fp.Center[0];
        const float dz = worldZ - fp.Center[2];
        const float distXZ = std::sqrt(dx * dx + dz * dz);
        if (fp.InnerIslandRadius > 0.25f && distXZ < fp.InnerIslandRadius) {
            continue;
        }
        float margin = env.JunctionExclusionMargin;
        for (const auto& cor : env.ExclusionCorridors) {
            if (cor.HalfWidthMeters > 0.0f &&
                worldX >= cor.BoundsMin[0] && worldX <= cor.BoundsMax[0] &&
                worldZ >= cor.BoundsMin[2] && worldZ <= cor.BoundsMax[2]) {
                margin = std::max(margin, std::max(0.0f, cor.HalfWidthMeters - fp.Radius));
            }
        }
        if (distXZ <= fp.Radius + margin) {
            outSample.ExcludedBySpline = true;
            return true;
        }
    }

    // Standalone carved-terrain exclusion corridors not already backed by a spline/junction
    for (const auto& cor : env.ExclusionCorridors) {
        if (cor.HalfWidthMeters <= 0.0f) continue;
        bool handled = false;
        if (env.SplineCurve && !env.SceneSplineIds.empty()) {
            for (const std::uint64_t sid : env.SceneSplineIds) {
                if (sid == cor.SourceEntityId) {
                    handled = true;
                    break;
                }
            }
        }
        if (!handled) {
            for (const auto& fp : env.JunctionFootprints) {
                const float cx = 0.5f * (cor.BoundsMin[0] + cor.BoundsMax[0]);
                const float cz = 0.5f * (cor.BoundsMin[2] + cor.BoundsMax[2]);
                if (std::hypot(fp.Center[0] - cx, fp.Center[2] - cz) <= fp.Radius + 2.0f) {
                    handled = true;
                    break;
                }
            }
        }
        if (!handled &&
            worldX >= cor.BoundsMin[0] && worldX <= cor.BoundsMax[0] &&
            worldZ >= cor.BoundsMin[2] && worldZ <= cor.BoundsMax[2]) {
            outSample.ExcludedBySpline = true;
            return true;
        }
    }

    return true;
}

ScatterCellEnvironmentGrid FoliageScatterEngine::CaptureCellEnvironmentGrid(const ScatterEnvironmentContext& env,
                                                                            std::int32_t cellX,
                                                                            std::int32_t cellZ,
                                                                            float cellSizeMeters,
                                                                            std::uint32_t gridSide) {
    ScatterCellEnvironmentGrid grid{};
    grid.CellX = cellX;
    grid.CellZ = cellZ;
    grid.CellSizeMeters = std::max(4.0f, cellSizeMeters);
    grid.GridSide = std::max<std::uint32_t>(2u, gridSide);
    grid.Samples.resize(static_cast<std::size_t>(grid.GridSide) * grid.GridSide);

    const float originX = static_cast<float>(cellX) * grid.CellSizeMeters;
    const float originZ = static_cast<float>(cellZ) * grid.CellSizeMeters;
    const float step = grid.CellSizeMeters / static_cast<float>(grid.GridSide - 1u);

    for (std::uint32_t iz = 0u; iz < grid.GridSide; ++iz) {
        const float wz = originZ + static_cast<float>(iz) * step;
        for (std::uint32_t ix = 0u; ix < grid.GridSide; ++ix) {
            const float wx = originX + static_cast<float>(ix) * step;
            (void)EvaluateWorldPoint(env, wx, wz, grid.Samples[static_cast<std::size_t>(iz) * grid.GridSide + ix]);
        }
    }
    return grid;
}

ScatterGridSample ScatterCellEnvironmentGrid::SampleBilinear(float worldX, float worldZ) const {
    ScatterGridSample out{};
    if (GridSide < 2u || Samples.size() < static_cast<std::size_t>(GridSide) * GridSide) {
        return out;
    }
    const float originX = static_cast<float>(CellX) * CellSizeMeters;
    const float originZ = static_cast<float>(CellZ) * CellSizeMeters;
    const float fx = std::clamp((worldX - originX) / CellSizeMeters, 0.0f, 1.0f) * static_cast<float>(GridSide - 1u);
    const float fz = std::clamp((worldZ - originZ) / CellSizeMeters, 0.0f, 1.0f) * static_cast<float>(GridSide - 1u);

    const std::uint32_t x0 = static_cast<std::uint32_t>(std::floor(fx));
    const std::uint32_t z0 = static_cast<std::uint32_t>(std::floor(fz));
    const std::uint32_t x1 = std::min(x0 + 1u, GridSide - 1u);
    const std::uint32_t z1 = std::min(z0 + 1u, GridSide - 1u);
    const float tx = fx - static_cast<float>(x0);
    const float tz = fz - static_cast<float>(z0);

    const auto& s00 = Samples[static_cast<std::size_t>(z0) * GridSide + x0];
    const auto& s10 = Samples[static_cast<std::size_t>(z0) * GridSide + x1];
    const auto& s01 = Samples[static_cast<std::size_t>(z1) * GridSide + x0];
    const auto& s11 = Samples[static_cast<std::size_t>(z1) * GridSide + x1];

    const auto lerp = [](float a, float b, float c, float d, float tx, float tz) {
        const float row0 = a + (b - a) * tx;
        const float row1 = c + (d - c) * tx;
        return row0 + (row1 - row0) * tz;
    };

    out.Valid = s00.Valid || s10.Valid || s01.Valid || s11.Valid;
    // Nearest-majority for boolean flags so hole/road edges remain conservative
    out.IsHole = s00.IsHole || s10.IsHole || s01.IsHole || s11.IsHole;
    out.ExcludedBySpline = s00.ExcludedBySpline || s10.ExcludedBySpline || s01.ExcludedBySpline || s11.ExcludedBySpline;
    out.Height = lerp(s00.Height, s10.Height, s01.Height, s11.Height, tx, tz);
    for (int i = 0; i < 3; ++i) {
        out.Normal[i] = lerp(s00.Normal[i], s10.Normal[i], s01.Normal[i], s11.Normal[i], tx, tz);
        out.GroundAlbedoRGB[i] = lerp(s00.GroundAlbedoRGB[i], s10.GroundAlbedoRGB[i],
                                      s01.GroundAlbedoRGB[i], s11.GroundAlbedoRGB[i], tx, tz);
    }
    const float nLen = std::sqrt(out.Normal[0] * out.Normal[0] + out.Normal[1] * out.Normal[1] + out.Normal[2] * out.Normal[2]);
    if (nLen > 1e-5f) {
        out.Normal[0] /= nLen; out.Normal[1] /= nLen; out.Normal[2] /= nLen;
    } else {
        out.Normal[0] = 0.0f; out.Normal[1] = 1.0f; out.Normal[2] = 0.0f;
    }
    for (int i = 0; i < 4; ++i) {
        out.LayerWeights[i] = lerp(s00.LayerWeights[i], s10.LayerWeights[i],
                                   s01.LayerWeights[i], s11.LayerWeights[i], tx, tz);
    }
    out.FlowWeight = lerp(s00.FlowWeight, s10.FlowWeight, s01.FlowWeight, s11.FlowWeight, tx, tz);
    return out;
}

bool FoliageScatterEngine::ScatterCellFromGrid(const ScatterCellEnvironmentGrid& grid,
                                               const std::vector<FoliageSpeciesRuntimeDesc>& palette,
                                               std::uint32_t globalSeedOffset,
                                               FoliageSpatialCell& outCell) {
    outCell = FoliageSpatialCell{};
    outCell.CellX = grid.CellX;
    outCell.CellZ = grid.CellZ;
    outCell.CellSizeMeters = grid.CellSizeMeters;

    const float originX = static_cast<float>(grid.CellX) * grid.CellSizeMeters;
    const float originZ = static_cast<float>(grid.CellZ) * grid.CellSizeMeters;
    float minY = std::numeric_limits<float>::max();
    float maxY = std::numeric_limits<float>::lowest();

    std::unordered_map<std::string, std::size_t> speciesGroupIndex;
    SpatialExclusionGrid spacingGrid(2.5f);

    auto makeCandidateInstance = [&](const FoliageSpeciesRuntimeDesc& sp,
                                     const ScatterGridSample& s,
                                     float wx,
                                     float wz,
                                     SplitMix64& rng,
                                     Kite::SDK::FoliageInstancePOD& outPod) -> bool {
        if (!s.Valid || s.IsHole || s.ExcludedBySpline) return false;
        if (s.Height < sp.MinHeight || s.Height > sp.MaxHeight) return false;
        const float ny = std::clamp(s.Normal[1], -1.0f, 1.0f);
        const float slopeDeg = std::acos(ny) * kRadToDeg;
        if (slopeDeg < sp.MinSlopeDeg || slopeDeg > sp.MaxSlopeDeg) return false;

        float maskWeight = 0.0f;
        for (int i = 0; i < 4; ++i) {
            maskWeight += s.LayerWeights[i] * sp.SplatLayerWeights[i];
        }
        if (sp.FlowmapWeight > 0.0f) {
            maskWeight *= (1.0f - sp.FlowmapWeight) + sp.FlowmapWeight * s.FlowWeight;
        }
        if (maskWeight <= 0.02f) return false;
        if (rng.NextFloat01() > std::clamp(maskWeight, 0.0f, 1.0f)) return false;

        if (sp.MinSpacingMeters > 0.0f && spacingGrid.HasNeighborCloserThan(wx, wz, sp.MinSpacingMeters)) {
            return false;
        }

        const float yaw = rng.NextFloat01() * kTwoPi;
        const float loS = std::min(sp.MinScale, sp.MaxScale);
        const float hiS = std::max(sp.MinScale, sp.MaxScale);
        const float sc = loS + rng.NextFloat01() * (hiS - loS);
        BuildInstanceTransformRows(wx, s.Height, wz, s.Normal[0], s.Normal[1], s.Normal[2],
                                   sp.AlignToNormalBlend, yaw, sc, outPod);
        outPod.Seed = rng.NextU32();
        outPod.GroundColorTintRGBA8 = PackRGBA8(s.GroundAlbedoRGB[0], s.GroundAlbedoRGB[1], s.GroundAlbedoRGB[2], 1.0f);
        outPod.ScaleBias = sc;
        outPod.DensityAndMaskFlags = 0x1u | (static_cast<std::uint32_t>(std::clamp(maskWeight, 0.0f, 1.0f) * 255.0f) << 8u);

        spacingGrid.Insert(wx, wz, sp.MinSpacingMeters);
        minY = std::min(minY, s.Height);
        maxY = std::max(maxY, s.Height + 6.0f * sc);
        return true;
    };

    // Pass 1: Independent / canopy species (ParentSpeciesId is empty)
    for (const auto& sp : palette) {
        if (!sp.ParentSpeciesId.empty() || sp.DensityPerSqM <= 0.0f) continue;

        FoliageCellSpeciesGroup grp{};
        grp.SpeciesId = sp.SpeciesId;
        grp.MaterialPath = sp.MaterialPath;
        grp.MeshPaths = sp.MeshPaths;
        grp.LODDistances = sp.LODDistances;
        grp.LODCount = sp.LODCount;
        grp.ShadowPolicy = sp.ShadowPolicy;
        grp.CullDistance = sp.CullDistance;
        grp.ScaleToZeroStart = sp.ScaleToZeroStart;
        grp.DitherTransitionWidth = sp.DitherTransitionWidth;
        grp.SpecHash = sp.SpecHash;

        const std::uint64_t seed =
            (static_cast<std::uint64_t>(static_cast<std::uint32_t>(grid.CellX)) << 32u) ^
            static_cast<std::uint64_t>(static_cast<std::uint32_t>(grid.CellZ)) ^
            HashStringFNV(sp.SpeciesId) ^
            (static_cast<std::uint64_t>(globalSeedOffset) * 0x9E3779B97F4A7C15ull);
        SplitMix64 rng{seed};

        const float cellArea = grid.CellSizeMeters * grid.CellSizeMeters;
        const std::uint32_t targetCount = static_cast<std::uint32_t>(
            std::min<float>(20000.0f, std::ceil(cellArea * sp.DensityPerSqM)));
        const std::uint32_t maxAttempts = targetCount * 3u + 16u;

        for (std::uint32_t attempt = 0u; attempt < maxAttempts && grp.Instances.size() < targetCount; ++attempt) {
            const float wx = originX + rng.NextFloat01() * grid.CellSizeMeters;
            const float wz = originZ + rng.NextFloat01() * grid.CellSizeMeters;
            const ScatterGridSample sample = grid.SampleBilinear(wx, wz);
            Kite::SDK::FoliageInstancePOD pod{};
            if (makeCandidateInstance(sp, sample, wx, wz, rng, pod)) {
                grp.Instances.push_back(pod);
            }
        }
        grp.VisibilityBitmask.assign((grp.Instances.size() + 63u) / 64u, ~0ull);

        const std::size_t idx = outCell.Species.size();
        speciesGroupIndex[sp.SpeciesId] = idx;
        outCell.Species.push_back(std::move(grp));
    }

    // Pass 2: Child clustered species attached radially around parent canopy instances
    for (const auto& sp : palette) {
        if (sp.ParentSpeciesId.empty()) continue;
        const auto parentIt = speciesGroupIndex.find(sp.ParentSpeciesId);
        if (parentIt == speciesGroupIndex.end()) continue;

        const auto& parentInstances = outCell.Species[parentIt->second].Instances;
        if (parentInstances.empty()) continue;

        FoliageCellSpeciesGroup grp{};
        grp.SpeciesId = sp.SpeciesId;
        grp.MaterialPath = sp.MaterialPath;
        grp.MeshPaths = sp.MeshPaths;
        grp.LODDistances = sp.LODDistances;
        grp.LODCount = sp.LODCount;
        grp.ShadowPolicy = sp.ShadowPolicy;
        grp.CullDistance = sp.CullDistance;
        grp.ScaleToZeroStart = sp.ScaleToZeroStart;
        grp.DitherTransitionWidth = sp.DitherTransitionWidth;
        grp.SpecHash = sp.SpecHash;

        const std::uint64_t seed =
            (static_cast<std::uint64_t>(static_cast<std::uint32_t>(grid.CellX)) << 32u) ^
            static_cast<std::uint64_t>(static_cast<std::uint32_t>(grid.CellZ)) ^
            HashStringFNV(sp.SpeciesId) ^ 0xA5A5A5A5A5A5A5A5ull ^
            (static_cast<std::uint64_t>(globalSeedOffset) * 0xBF58476D1CE4E5B9ull);
        SplitMix64 rng{seed};

        const std::uint32_t cMin = std::min(sp.ClusterCountMin, sp.ClusterCountMax);
        const std::uint32_t cMax = std::max(sp.ClusterCountMin, sp.ClusterCountMax);
        const float rMin = std::max(0.1f, std::min(sp.ClusterRadiusMin, sp.ClusterRadiusMax));
        const float rMax = std::max(rMin, std::max(sp.ClusterRadiusMin, sp.ClusterRadiusMax));

        for (const auto& parent : parentInstances) {
            const float px = parent.TransformRow0[3];
            const float pz = parent.TransformRow2[3];
            const std::uint32_t count = cMin + (cMax > cMin ? (rng.NextU32() % (cMax - cMin + 1u)) : 0u);
            for (std::uint32_t k = 0u; k < count * 2u; ++k) {
                const float angle = rng.NextFloat01() * kTwoPi;
                const float rad = rMin + rng.NextFloat01() * (rMax - rMin);
                const float wx = px + std::cos(angle) * rad;
                const float wz = pz + std::sin(angle) * rad;
                if (wx < originX || wx >= originX + grid.CellSizeMeters ||
                    wz < originZ || wz >= originZ + grid.CellSizeMeters) {
                    continue;
                }
                const ScatterGridSample sample = grid.SampleBilinear(wx, wz);
                Kite::SDK::FoliageInstancePOD pod{};
                if (makeCandidateInstance(sp, sample, wx, wz, rng, pod)) {
                    grp.Instances.push_back(pod);
                    if (grp.Instances.size() >= parentInstances.size() * cMax) break;
                }
            }
        }
        grp.VisibilityBitmask.assign((grp.Instances.size() + 63u) / 64u, ~0ull);
        speciesGroupIndex[sp.SpeciesId] = outCell.Species.size();
        outCell.Species.push_back(std::move(grp));
    }

    if (minY > maxY) {
        minY = 0.0f;
        maxY = 16.0f;
    }
    outCell.BoundsMin = {originX, minY, originZ};
    outCell.BoundsMax = {originX + grid.CellSizeMeters, maxY, originZ + grid.CellSizeMeters};
    outCell.Resident = true;
    outCell.Dirty = false;
    return true;
}

bool FoliageScatterEngine::ScatterCellDirect(const ScatterEnvironmentContext& env,
                                             const std::vector<FoliageSpeciesRuntimeDesc>& palette,
                                             std::int32_t cellX,
                                             std::int32_t cellZ,
                                             float cellSizeMeters,
                                             std::uint32_t globalSeedOffset,
                                             FoliageSpatialCell& outCell) {
    const auto grid = CaptureCellEnvironmentGrid(env, cellX, cellZ, cellSizeMeters, 17u);
    return ScatterCellFromGrid(grid, palette, globalSeedOffset, outCell);
}

} // namespace KiteFoliage
