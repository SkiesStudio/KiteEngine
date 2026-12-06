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

float Hash2D01(std::int32_t ix, std::int32_t iz) noexcept {
    std::uint64_t h = (static_cast<std::uint64_t>(static_cast<std::uint32_t>(ix)) << 32u) |
                      static_cast<std::uint64_t>(static_cast<std::uint32_t>(iz));
    h ^= h >> 30u;
    h *= 0xBF58476D1CE4E5B9ull;
    h ^= h >> 27u;
    h *= 0x94D049BB133111EBull;
    h ^= h >> 31u;
    return static_cast<float>(h >> 40u) * (1.0f / 16777216.0f);
}

float SmoothValueNoise2D(float x, float z) noexcept {
    const float fx0 = std::floor(x);
    const float fz0 = std::floor(z);
    const auto ix = static_cast<std::int32_t>(fx0);
    const auto iz = static_cast<std::int32_t>(fz0);
    const float tx = x - fx0;
    const float tz = z - fz0;
    const float ux = tx * tx * (3.0f - 2.0f * tx);
    const float uz = tz * tz * (3.0f - 2.0f * tz);
    const float a = Hash2D01(ix, iz);
    const float b = Hash2D01(ix + 1, iz);
    const float c = Hash2D01(ix, iz + 1);
    const float d = Hash2D01(ix + 1, iz + 1);
    return (a + (b - a) * ux) + ((c + (d - c) * ux) - (a + (b - a) * ux)) * uz;
}

void UnpackTerrainLayers(const Kite::SDK::Contracts::TerrainSurfaceSampleV1& ts,
                         std::array<float, 8>& outWeights) noexcept {
    outWeights.fill(0.0f);
    bool hasExplicitIndices = false;
    for (int i = 0; i < 4; ++i) {
        if (ts.LayerIndices[i] > 0u) {
            hasExplicitIndices = true;
            break;
        }
    }
    if (hasExplicitIndices) {
        for (int i = 0; i < 4; ++i) {
            const std::uint32_t idx = ts.LayerIndices[i];
            if (idx < 8u) {
                outWeights[idx] += std::max(0.0f, ts.LayerWeights[i]);
            }
        }
    } else {
        for (int i = 0; i < 4; ++i) {
            outWeights[i] = std::max(0.0f, ts.LayerWeights[i]);
        }
    }
}

class SpatialExclusionGrid {
public:
    explicit SpatialExclusionGrid(float cellSize)
        : m_CellSize(std::max(0.5f, cellSize)) {}

    bool HasNeighborCloserThan(float x, float z, float minDist) const {
        if (minDist <= 0.0f) {
            return false;
        }
        const float minSq = minDist * minDist;
        const auto gx = static_cast<std::int32_t>(std::floor(x / m_CellSize));
        const auto gz = static_cast<std::int32_t>(std::floor(z / m_CellSize));
        const auto range = std::max<std::int32_t>(1, static_cast<std::int32_t>(std::ceil(minDist / m_CellSize)));

        for (std::int32_t dz = -range; dz <= range; ++dz) {
            for (std::int32_t dx = -range; dx <= range; ++dx) {
                const auto it = m_Buckets.find(Key(gx + dx, gz + dz));
                if (it == m_Buckets.end()) {
                    continue;
                }
                for (const auto& pt : it->second) {
                    const float ex = pt.X - x;
                    const float ez = pt.Z - z;
                    const float effMin = std::max(minDist, pt.Radius);
                    if ((ex * ex + ez * ez) < (effMin * effMin) - 1e-4f ||
                        (ex * ex + ez * ez) < minSq - 1e-4f) {
                        return true;
                    }
                }
            }
        }
        return false;
    }

    void Insert(float x, float z, float radius) {
        const auto gx = static_cast<std::int32_t>(std::floor(x / m_CellSize));
        const auto gz = static_cast<std::int32_t>(std::floor(z / m_CellSize));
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

template <typename SampleFn>
bool ScatterCellWithSampler(std::int32_t cellX,
                            std::int32_t cellZ,
                            float cellSizeMeters,
                            const std::vector<FoliageSpeciesRuntimeDesc>& palette,
                            std::uint32_t globalSeedOffset,
                            bool includeProceduralOnly,
                            SampleFn&& samplePointFn,
                            FoliageSpatialCell& outCell) {
    outCell = FoliageSpatialCell{};
    outCell.CellX = cellX;
    outCell.CellZ = cellZ;
    outCell.CellSizeMeters = std::max(4.0f, cellSizeMeters);

    const double originX = static_cast<double>(cellX) * static_cast<double>(outCell.CellSizeMeters);
    const double originZ = static_cast<double>(cellZ) * static_cast<double>(outCell.CellSizeMeters);
    float minY = std::numeric_limits<float>::max();
    float maxY = std::numeric_limits<float>::lowest();

    std::unordered_map<std::string, std::size_t> speciesGroupIndex;
    SpatialExclusionGrid spacingGrid(2.5f);
    SpatialExclusionGrid canopyGrid(6.0f);

    auto makeCandidateInstance = [&](const FoliageSpeciesRuntimeDesc& sp,
                                     const ScatterGridSample& s,
                                     float wx,
                                     float wz,
                                     SplitMix64& rng,
                                     Kite::SDK::FoliageInstancePOD& outPod) -> bool {
        if (!s.Valid || s.IsHole || s.ExcludedBySpline) {
            return false;
        }
        if (s.Height < sp.MinHeight || s.Height > sp.MaxHeight) {
            return false;
        }
        const float ny = std::clamp(s.Normal[1], -1.0f, 1.0f);
        const float slopeDeg = std::acos(ny) * kRadToDeg;
        if (slopeDeg < sp.MinSlopeDeg || slopeDeg > sp.MaxSlopeDeg) {
            return false;
        }

        float maskWeight = 0.0f;
        for (int i = 0; i < 8; ++i) {
            maskWeight += s.LayerWeights[static_cast<std::size_t>(i)] * sp.SplatLayerWeights[static_cast<std::size_t>(i)];
        }
        if (sp.FlowmapWeight > 0.0f) {
            maskWeight *= (1.0f - sp.FlowmapWeight) + sp.FlowmapWeight * s.FlowWeight;
        }
        if (sp.NoiseClumpingScale > 0.0f && sp.NoiseClumpingStrength > 0.0f) {
            const float clump = FoliageScatterEngine::SampleClumpingNoise2D(wx, wz, sp.NoiseClumpingScale);
            maskWeight *= (1.0f - sp.NoiseClumpingStrength) + sp.NoiseClumpingStrength * clump;
        }
        if (sp.ShadeTolerance < 0.999f && canopyGrid.HasNeighborCloserThan(wx, wz, 0.01f)) {
            maskWeight *= std::clamp(sp.ShadeTolerance, 0.0f, 1.0f);
        }
        if (maskWeight <= 0.02f) {
            return false;
        }
        if (rng.NextFloat01() > std::clamp(maskWeight, 0.0f, 1.0f)) {
            return false;
        }
        if (sp.MinSpacingMeters > 0.0f && spacingGrid.HasNeighborCloserThan(wx, wz, sp.MinSpacingMeters)) {
            return false;
        }

        const float yaw = rng.NextFloat01() * kTwoPi;
        const float loS = std::min(sp.MinScale, sp.MaxScale);
        const float hiS = std::max(sp.MinScale, sp.MaxScale);
        const float sc = loS + rng.NextFloat01() * (hiS - loS);
        FoliageScatterEngine::BuildTransformRows(
            wx, s.Height, wz, s.Normal[0], s.Normal[1], s.Normal[2],
            sp.AlignToNormalBlend, yaw, sc, outPod);
        outPod.Seed = rng.NextU32();
        outPod.GroundColorTintRGBA8 = FoliageScatterEngine::PackRGBA8(
            s.GroundAlbedoRGB[0], s.GroundAlbedoRGB[1], s.GroundAlbedoRGB[2], 1.0f);
        outPod.ScaleBias = sc;
        outPod.DensityAndMaskFlags =
            kFoliageInstanceFlagActive |
            (static_cast<std::uint32_t>(std::clamp(maskWeight, 0.0f, 1.0f) * 255.0f) << 8u);

        spacingGrid.Insert(wx, wz, sp.MinSpacingMeters);
        if (sp.CanopyRadiusMeters > 0.0f) {
            canopyGrid.Insert(wx, wz, sp.CanopyRadiusMeters * sc);
        }
        minY = std::min(minY, s.Height);
        maxY = std::max(maxY, s.Height + 6.0f * sc);
        return true;
    };

    // Order independent species so canopy-casting species run before shade-sensitive understory species
    std::vector<const FoliageSpeciesRuntimeDesc*> indepOrder;
    for (const auto& sp : palette) {
        if (!sp.ParentSpeciesId.empty() || sp.DensityPerSqM <= 0.0f) {
            continue;
        }
        if (!includeProceduralOnly && sp.IsProceduralOnly) {
            continue;
        }
        indepOrder.push_back(&sp);
    }
    std::stable_sort(indepOrder.begin(), indepOrder.end(),
                     [](const FoliageSpeciesRuntimeDesc* a, const FoliageSpeciesRuntimeDesc* b) {
                         return (a->CanopyRadiusMeters > 0.0f) > (b->CanopyRadiusMeters > 0.0f);
                     });

    for (const FoliageSpeciesRuntimeDesc* spPtr : indepOrder) {
        const auto& sp = *spPtr;
        FoliageCellSpeciesGroup grp{};
        grp.SpeciesId = sp.SpeciesId;
        grp.MaterialPath = sp.MaterialPath;
        grp.MeshPaths = sp.MeshPaths;
        grp.LODDistances = sp.LODDistances;
        grp.LODCount = sp.LODCount;
        grp.ImpostorAlbedoPath = sp.ImpostorAlbedoPath;
        grp.ImpostorNormalPath = sp.ImpostorNormalPath;
        grp.ImpostorDepthPath = sp.ImpostorDepthPath;
        grp.ShadowPolicy = sp.ShadowPolicy;
        grp.CullDistance = sp.CullDistance;
        grp.ScaleToZeroStart = sp.ScaleToZeroStart;
        grp.DitherTransitionWidth = sp.DitherTransitionWidth;
        grp.EnableNanite = sp.EnableNanite;
        grp.SpecHash = sp.SpecHash;

        const std::uint64_t seed =
            (static_cast<std::uint64_t>(static_cast<std::uint32_t>(cellX)) << 32u) ^
            static_cast<std::uint64_t>(static_cast<std::uint32_t>(cellZ)) ^
            HashStringFNV(sp.SpeciesId) ^
            (static_cast<std::uint64_t>(globalSeedOffset) * 0x9E3779B97F4A7C15ull);
        SplitMix64 rng{seed};

        const float cellArea = outCell.CellSizeMeters * outCell.CellSizeMeters;
        const std::uint32_t targetCount = static_cast<std::uint32_t>(
            std::min<float>(20000.0f, std::ceil(cellArea * sp.DensityPerSqM)));
        const std::uint32_t maxAttempts = targetCount * 3u + 16u;

        for (std::uint32_t attempt = 0u; attempt < maxAttempts && grp.Instances.size() < targetCount; ++attempt) {
            const double wxD = originX + static_cast<double>(rng.NextFloat01()) * outCell.CellSizeMeters;
            const double wzD = originZ + static_cast<double>(rng.NextFloat01()) * outCell.CellSizeMeters;
            ScatterGridSample sample{};
            if (samplePointFn(wxD, wzD, sample)) {
                Kite::SDK::FoliageInstancePOD pod{};
                if (makeCandidateInstance(sp, sample, static_cast<float>(wxD), static_cast<float>(wzD), rng, pod)) {
                    grp.Instances.push_back(pod);
                }
            }
        }
        grp.VisibilityBitmask.assign((grp.Instances.size() + 63u) / 64u, ~0ull);
        speciesGroupIndex[sp.SpeciesId] = outCell.Species.size();
        outCell.Species.push_back(std::move(grp));
    }

    // Pass 2: Child clustered species radially around parent canopy instances
    for (const auto& sp : palette) {
        if (sp.ParentSpeciesId.empty()) {
            continue;
        }
        if (!includeProceduralOnly && sp.IsProceduralOnly) {
            continue;
        }
        const auto parentIt = speciesGroupIndex.find(sp.ParentSpeciesId);
        if (parentIt == speciesGroupIndex.end()) {
            continue;
        }
        const auto& parentInstances = outCell.Species[parentIt->second].Instances;
        if (parentInstances.empty()) {
            continue;
        }

        FoliageCellSpeciesGroup grp{};
        grp.SpeciesId = sp.SpeciesId;
        grp.MaterialPath = sp.MaterialPath;
        grp.MeshPaths = sp.MeshPaths;
        grp.LODDistances = sp.LODDistances;
        grp.LODCount = sp.LODCount;
        grp.ImpostorAlbedoPath = sp.ImpostorAlbedoPath;
        grp.ImpostorNormalPath = sp.ImpostorNormalPath;
        grp.ImpostorDepthPath = sp.ImpostorDepthPath;
        grp.ShadowPolicy = sp.ShadowPolicy;
        grp.CullDistance = sp.CullDistance;
        grp.ScaleToZeroStart = sp.ScaleToZeroStart;
        grp.DitherTransitionWidth = sp.DitherTransitionWidth;
        grp.EnableNanite = sp.EnableNanite;
        grp.SpecHash = sp.SpecHash;

        const std::uint64_t seed =
            (static_cast<std::uint64_t>(static_cast<std::uint32_t>(cellX)) << 32u) ^
            static_cast<std::uint64_t>(static_cast<std::uint32_t>(cellZ)) ^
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
                if (wx < originX || wx >= originX + outCell.CellSizeMeters ||
                    wz < originZ || wz >= originZ + outCell.CellSizeMeters) {
                    continue;
                }
                ScatterGridSample sample{};
                if (samplePointFn(static_cast<double>(wx), static_cast<double>(wz), sample)) {
                    Kite::SDK::FoliageInstancePOD pod{};
                    if (makeCandidateInstance(sp, sample, wx, wz, rng, pod)) {
                        grp.Instances.push_back(pod);
                        if (grp.Instances.size() >= parentInstances.size() * cMax) {
                            break;
                        }
                    }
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
    outCell.BoundsMin = {static_cast<float>(originX), minY, static_cast<float>(originZ)};
    outCell.BoundsMax = {static_cast<float>(originX) + outCell.CellSizeMeters, maxY, static_cast<float>(originZ) + outCell.CellSizeMeters};
    outCell.Resident = true;
    outCell.Dirty = false;
    return true;
}

} // namespace

float FoliageScatterEngine::SampleClumpingNoise2D(float worldX, float worldZ, float scale) noexcept {
    if (!(scale > 0.0f)) {
        return 1.0f;
    }
    const float n0 = SmoothValueNoise2D(worldX * scale, worldZ * scale);
    const float n1 = SmoothValueNoise2D(worldX * scale * 2.13f + 17.3f, worldZ * scale * 2.13f - 9.7f);
    return std::clamp(0.67f * n0 + 0.33f * n1, 0.0f, 1.0f);
}

std::uint32_t FoliageScatterEngine::PackRGBA8(float r, float g, float b, float a) {
    const auto toByte = [](float v) -> std::uint32_t {
        return static_cast<std::uint32_t>(std::clamp(std::lround(v * 255.0f), 0l, 255l));
    };
    return (toByte(r)) | (toByte(g) << 8u) | (toByte(b) << 16u) | (toByte(a) << 24u);
}

void FoliageScatterEngine::BuildTransformRows(float x,
                                              float y,
                                              float z,
                                              float normalX,
                                              float normalY,
                                              float normalZ,
                                              float alignBlend,
                                              float yawRad,
                                              float uniformScale,
                                              Kite::SDK::FoliageInstancePOD& outPod) noexcept {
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

    const float fx0 = std::cos(yawRad);
    const float fy0 = 0.0f;
    const float fz0 = std::sin(yawRad);
    float rx = uy * fz0 - uz * fy0;
    float ry = uz * fx0 - ux * fz0;
    float rz = ux * fy0 - uy * fx0;
    const float rLen = std::sqrt(rx * rx + ry * ry + rz * rz);
    if (rLen < 1e-5f) {
        rx = 1.0f; ry = 0.0f; rz = 0.0f;
    } else {
        rx /= rLen; ry /= rLen; rz /= rLen;
    }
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
        ctx.TerrainWorldGrid = static_cast<const Kite::SDK::Contracts::TerrainWorldGridInterfaceV1*>(
            bus->QueryPluginInterface(
                bus->User, owner, Kite::SDK::Contracts::kTerrainWorldGridInterfaceV1,
                sizeof(Kite::SDK::Contracts::TerrainWorldGridInterfaceV1)));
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
    return EvaluateWorldPointD(env, static_cast<double>(worldX), static_cast<double>(worldZ), outSample);
}

bool FoliageScatterEngine::EvaluateWorldPointD(const ScatterEnvironmentContext& env,
                                               double worldX,
                                               double worldZ,
                                               ScatterGridSample& outSample) {
    outSample = ScatterGridSample{};
    const float fx = static_cast<float>(worldX);
    const float fz = static_cast<float>(worldZ);

    if (env.TerrainWorldGrid && env.TerrainWorldGrid->SampleSurfaceD && env.SceneId != 0ull) {
        Kite::SDK::Contracts::TerrainSurfaceSampleV1 ts{};
        ts.StructSize = sizeof(ts);
        ts.Version = Kite::SDK::Version;
        if (env.TerrainWorldGrid->SampleSurfaceD(env.TerrainWorldGrid->User, env.SceneId, worldX, worldZ, &ts) &&
            ts.Found != 0u) {
            outSample.Valid = true;
            outSample.IsHole = (ts.IsHole != 0u);
            outSample.Height = ts.Height;
            std::copy_n(ts.Normal, 3, outSample.Normal);
            std::copy_n(ts.GroundAlbedoRGB, 3, outSample.GroundAlbedoRGB);
            UnpackTerrainLayers(ts, outSample.LayerWeights);
        }
    } else if (env.TerrainSurface && env.TerrainSurface->SampleSurface && env.SceneId != 0ull) {
        Kite::SDK::Contracts::TerrainSurfaceSampleV1 ts{};
        ts.StructSize = sizeof(ts);
        ts.Version = Kite::SDK::Version;
        if (env.TerrainSurface->SampleSurface(env.TerrainSurface->User, env.SceneId, fx, fz, &ts) &&
            ts.Found != 0u) {
            outSample.Valid = true;
            outSample.IsHole = (ts.IsHole != 0u);
            outSample.Height = ts.Height;
            std::copy_n(ts.Normal, 3, outSample.Normal);
            std::copy_n(ts.GroundAlbedoRGB, 3, outSample.GroundAlbedoRGB);
            UnpackTerrainLayers(ts, outSample.LayerWeights);
        }
    } else if (env.WorldQuery && env.Owner != 0ull && env.SceneId != 0ull) {
        Kite::SDK::WorldTerrainSamplePOD ws{};
        ws.StructSize = sizeof(ws);
        ws.Version = Kite::SDK::Version;
        const bool hasDouble =
            (env.WorldQuery->StructSize >= sizeof(Kite::SDK::WorldQueryService) &&
             env.WorldQuery->SampleTerrainSurfaceD != nullptr);
        const auto status = hasDouble
            ? env.WorldQuery->SampleTerrainSurfaceD(env.WorldQuery->User, env.Owner, env.SceneId, worldX, worldZ, &ws)
            : (env.WorldQuery->SampleTerrainSurface
                   ? env.WorldQuery->SampleTerrainSurface(env.WorldQuery->User, env.Owner, env.SceneId, fx, fz, &ws)
                   : Kite::SDK::WorldQueryStatus::NotFound);
        if (status == Kite::SDK::WorldQueryStatus::Ok && ws.Valid != 0u) {
            outSample.Valid = true;
            outSample.IsHole = (ws.IsHole != 0u);
            outSample.Height = ws.Height;
            std::copy_n(ws.Normal, 3, outSample.Normal);
            outSample.LayerWeights.fill(0.0f);
            outSample.LayerWeights[std::min<std::size_t>(ws.DominantLayerIndex, 7u)] = 1.0f;
        }
    }

    if (!outSample.Valid) {
        if (!env.FallbackFlatIfNoTerrain) {
            return false;
        }
        outSample.Valid = true;
        outSample.Height = 0.0f;
    }

    if (env.TerrainFlowmap && env.TerrainFlowmap->SampleFlowmap && env.SceneId != 0ull) {
        Kite::SDK::Contracts::TerrainFlowmapSampleV1 fm{};
        fm.StructSize = sizeof(fm);
        fm.Version = Kite::SDK::Version;
        if (env.TerrainFlowmap->SampleFlowmap(env.TerrainFlowmap->User, env.SceneId, fx, fz, &fm) &&
            fm.Found != 0u) {
            outSample.FlowWeight = fm.FlowWeight;
        }
    }

    if (env.SplineCurve && env.SplineCurve->ClosestPoint && env.SceneId != 0ull && !env.SceneSplineIds.empty()) {
        const float queryPos[3]{fx, outSample.Height, fz};
        for (const std::uint64_t splineId : env.SceneSplineIds) {
            Kite::SDK::Contracts::SplineSampleV1 sp{};
            sp.StructSize = sizeof(sp);
            sp.Version = Kite::SDK::Version;
            if (env.SplineCurve->ClosestPoint(env.SplineCurve->User, env.SceneId, splineId, queryPos, &sp) &&
                sp.Valid != 0u) {
                const float dx = fx - sp.Position[0];
                const float dz = fz - sp.Position[2];
                const float distXZ = std::sqrt(dx * dx + dz * dz);
                float halfCorridor = std::max(0.25f, sp.Width * 0.5f) + env.SplineExclusionMargin;
                bool hasOverheadClearance = false;
                for (const auto& cor : env.ExclusionCorridors) {
                    if (cor.SourceEntityId == splineId && cor.HalfWidthMeters > 0.0f) {
                        halfCorridor = std::max(halfCorridor, cor.HalfWidthMeters);
                        if (cor.VerticalClearanceMeters > 0.0f &&
                            cor.BoundsMin[1] >= outSample.Height + cor.VerticalClearanceMeters) {
                            hasOverheadClearance = true;
                        }
                    }
                }
                if (!hasOverheadClearance && distXZ <= halfCorridor) {
                    outSample.ExcludedBySpline = true;
                    return true;
                }
            }
        }
    }

    for (const auto& fp : env.JunctionFootprints) {
        const float dx = fx - fp.Center[0];
        const float dz = fz - fp.Center[2];
        const float distXZ = std::sqrt(dx * dx + dz * dz);
        if (fp.InnerIslandRadius > 0.25f && distXZ < fp.InnerIslandRadius) {
            continue;
        }
        float margin = env.JunctionExclusionMargin;
        for (const auto& cor : env.ExclusionCorridors) {
            if (cor.HalfWidthMeters > 0.0f &&
                fx >= cor.BoundsMin[0] && fx <= cor.BoundsMax[0] &&
                fz >= cor.BoundsMin[2] && fz <= cor.BoundsMax[2]) {
                margin = std::max(margin, std::max(0.0f, cor.HalfWidthMeters - fp.Radius));
            }
        }
        if (distXZ <= fp.Radius + margin) {
            outSample.ExcludedBySpline = true;
            return true;
        }
    }

    for (const auto& cor : env.ExclusionCorridors) {
        if (cor.HalfWidthMeters <= 0.0f) {
            continue;
        }
        if (cor.VerticalClearanceMeters > 0.0f &&
            cor.BoundsMin[1] >= outSample.Height + cor.VerticalClearanceMeters) {
            continue;
        }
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
            fx >= cor.BoundsMin[0] && fx <= cor.BoundsMax[0] &&
            fz >= cor.BoundsMin[2] && fz <= cor.BoundsMax[2]) {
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

    const double originX = static_cast<double>(cellX) * static_cast<double>(grid.CellSizeMeters);
    const double originZ = static_cast<double>(cellZ) * static_cast<double>(grid.CellSizeMeters);
    const double step = static_cast<double>(grid.CellSizeMeters) / static_cast<double>(grid.GridSide - 1u);

    for (std::uint32_t iz = 0u; iz < grid.GridSide; ++iz) {
        const double wz = originZ + static_cast<double>(iz) * step;
        for (std::uint32_t ix = 0u; ix < grid.GridSide; ++ix) {
            const double wx = originX + static_cast<double>(ix) * step;
            (void)EvaluateWorldPointD(env, wx, wz, grid.Samples[static_cast<std::size_t>(iz) * grid.GridSide + ix]);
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

    const auto lerp = [](float a, float b, float c, float d, float txv, float tzv) {
        const float row0 = a + (b - a) * txv;
        const float row1 = c + (d - c) * txv;
        return row0 + (row1 - row0) * tzv;
    };

    out.Valid = s00.Valid || s10.Valid || s01.Valid || s11.Valid;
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
    for (std::size_t i = 0; i < 8u; ++i) {
        out.LayerWeights[i] = lerp(s00.LayerWeights[i], s10.LayerWeights[i],
                                   s01.LayerWeights[i], s11.LayerWeights[i], tx, tz);
    }
    out.FlowWeight = lerp(s00.FlowWeight, s10.FlowWeight, s01.FlowWeight, s11.FlowWeight, tx, tz);
    return out;
}

bool FoliageScatterEngine::ScatterCellFromGrid(const ScatterCellEnvironmentGrid& grid,
                                               const std::vector<FoliageSpeciesRuntimeDesc>& palette,
                                               std::uint32_t globalSeedOffset,
                                               FoliageSpatialCell& outCell,
                                               bool includeProceduralOnly) {
    return ScatterCellWithSampler(
        grid.CellX, grid.CellZ, grid.CellSizeMeters, palette, globalSeedOffset, includeProceduralOnly,
        [&grid](double wxD, double wzD, ScatterGridSample& outSample) {
            outSample = grid.SampleBilinear(static_cast<float>(wxD), static_cast<float>(wzD));
            return outSample.Valid;
        },
        outCell);
}

bool FoliageScatterEngine::ScatterCellDirect(const ScatterEnvironmentContext& env,
                                             const std::vector<FoliageSpeciesRuntimeDesc>& palette,
                                             std::int32_t cellX,
                                             std::int32_t cellZ,
                                             float cellSizeMeters,
                                             std::uint32_t globalSeedOffset,
                                             FoliageSpatialCell& outCell,
                                             bool includeProceduralOnly) {
    return ScatterCellWithSampler(
        cellX, cellZ, cellSizeMeters, palette, globalSeedOffset, includeProceduralOnly,
        [&env](double wxD, double wzD, ScatterGridSample& outSample) {
            return EvaluateWorldPointD(env, wxD, wzD, outSample);
        },
        outCell);
}

} // namespace KiteFoliage
