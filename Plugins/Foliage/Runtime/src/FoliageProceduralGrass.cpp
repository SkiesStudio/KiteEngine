#include <KiteFoliage/FoliageProceduralGrass.hpp>

#include <algorithm>
#include <cmath>
#include <unordered_map>

namespace KiteFoliage {
namespace {

constexpr float kTwoPi = 6.28318530717958647692f;
constexpr float kRadToDeg = 180.0f / 3.14159265358979323846f;

std::uint64_t MixSeed64(std::uint64_t x) noexcept {
    x += 0x9E3779B97F4A7C15ull;
    x = (x ^ (x >> 30u)) * 0xBF58476D1CE4E5B9ull;
    x = (x ^ (x >> 27u)) * 0x94D049BB133111EBull;
    return x ^ (x >> 31u);
}

std::uint64_t HashStr(const std::string& s) noexcept {
    std::uint64_t h = 14695981039346656037ull;
    for (unsigned char c : s) {
        h ^= c;
        h *= 1099511628211ull;
    }
    return h;
}

float U64ToFloat01(std::uint64_t v) noexcept {
    return static_cast<float>(v >> 40u) * (1.0f / 16777216.0f);
}

std::uint64_t PackTileKey(std::int32_t tx, std::int32_t tz) noexcept {
    return (static_cast<std::uint64_t>(static_cast<std::uint32_t>(tx)) << 32u) |
           static_cast<std::uint64_t>(static_cast<std::uint32_t>(tz));
}

void DestroyTileBatches(const Kite::SDK::ProceduralGeometryService* procGeo,
                        std::uint64_t owner,
                        std::uint64_t sceneId,
                        ProceduralGrassTile& tile) {
    if (procGeo && procGeo->DestroyInstancedBatch && owner != 0ull && sceneId != 0ull) {
        for (auto& g : tile.Species) {
            if (g.BatchId != 0ull) {
                procGeo->DestroyInstancedBatch(procGeo->User, owner, sceneId, g.BatchId);
                g.BatchId = 0ull;
            }
        }
    }
    for (auto& g : tile.Species) {
        g.Instances.clear();
        g.Instances.shrink_to_fit();
        g.VisibilityBitmask.clear();
        g.VisibilityBitmask.shrink_to_fit();
    }
    tile.Resident = false;
}

struct GrassAsyncJob {
    NativeFoliageVolume* Volume = nullptr;
    std::shared_ptr<std::atomic<bool>> VolumeAlive;
    ScatterEnvironmentContext Env;
    std::vector<FoliageSpeciesRuntimeDesc> Palette;
    std::vector<CanopyOccluderDisc> CanopyDiscs;
    std::int32_t TileX = 0;
    std::int32_t TileZ = 0;
    float TileSizeMeters = 16.0f;
    std::uint32_t SeedOffset = 0u;
    std::atomic<std::uint32_t>* PendingCounter = nullptr;
    ProceduralGrassTile BuiltTile{};
    bool Succeeded = false;
};

void GrassJobWork(void* raw) noexcept {
    auto* job = static_cast<GrassAsyncJob*>(raw);
    if (!job) {
        return;
    }
    job->Succeeded = FoliageProceduralGrassStreamer::GenerateTileSync(
        job->Env, job->Palette, job->CanopyDiscs,
        job->TileX, job->TileZ, job->TileSizeMeters, job->SeedOffset, job->BuiltTile);
}

void GrassJobComplete(void* raw) noexcept {
    auto* job = static_cast<GrassAsyncJob*>(raw);
    if (!job) {
        return;
    }
    if (job->Volume && job->VolumeAlive && job->VolumeAlive->load(std::memory_order_acquire) && job->Succeeded) {
        bool replaced = false;
        for (auto& existing : job->Volume->ProceduralGrassTiles) {
            if (existing.TileX == job->BuiltTile.TileX && existing.TileZ == job->BuiltTile.TileZ) {
                for (auto& sp : job->BuiltTile.Species) {
                    for (const auto& oldSp : existing.Species) {
                        if (oldSp.SpeciesId == sp.SpeciesId) {
                            sp.BatchId = oldSp.BatchId;
                            break;
                        }
                    }
                }
                existing = std::move(job->BuiltTile);
                replaced = true;
                break;
            }
        }
        if (!replaced) {
            job->Volume->ProceduralGrassTiles.push_back(std::move(job->BuiltTile));
        }
        ++job->Volume->ContentRevision;
    }
    if (job->PendingCounter && job->PendingCounter->load(std::memory_order_acquire) > 0u) {
        job->PendingCounter->fetch_sub(1u, std::memory_order_release);
    }
}

void GrassJobDestroy(void* raw) noexcept {
    delete static_cast<GrassAsyncJob*>(raw);
}

bool IsUnderCanopy(const std::unordered_map<std::uint64_t, std::vector<CanopyOccluderDisc>>& buckets,
                   float bucketSize,
                   float wx,
                   float wz) noexcept {
    const auto bx = static_cast<std::int32_t>(std::floor(wx / bucketSize));
    const auto bz = static_cast<std::int32_t>(std::floor(wz / bucketSize));
    for (std::int32_t dz = -1; dz <= 1; ++dz) {
        for (std::int32_t dx = -1; dx <= 1; ++dx) {
            const auto it = buckets.find(PackTileKey(bx + dx, bz + dz));
            if (it == buckets.end()) {
                continue;
            }
            for (const auto& d : it->second) {
                const float rx = d.X - wx;
                const float rz = d.Z - wz;
                if (rx * rx + rz * rz <= d.Radius * d.Radius) {
                    return true;
                }
            }
        }
    }
    return false;
}

} // namespace

void FoliageProceduralGrassStreamer::CollectCanopyOccluders(const std::vector<FoliageSpatialCell>& cells,
                                                            const std::vector<FoliageSpeciesRuntimeDesc>& palette,
                                                            std::vector<CanopyOccluderDisc>& outDiscs) {
    outDiscs.clear();
    std::unordered_map<std::string, float> radiusBySpecies;
    for (const auto& sp : palette) {
        if (sp.CanopyRadiusMeters > 0.0f) {
            radiusBySpecies[sp.SpeciesId] = sp.CanopyRadiusMeters;
        }
    }
    if (radiusBySpecies.empty()) {
        return;
    }
    for (const auto& cell : cells) {
        for (const auto& g : cell.Species) {
            const auto it = radiusBySpecies.find(g.SpeciesId);
            if (it == radiusBySpecies.end()) {
                continue;
            }
            const float baseR = it->second;
            for (const auto& inst : g.Instances) {
                if ((inst.DensityAndMaskFlags & kFoliageInstanceFlagFelled) != 0u) {
                    continue;
                }
                const float sc = std::clamp(inst.ScaleBias, 0.2f, 4.0f);
                outDiscs.push_back({inst.TransformRow0[3], inst.TransformRow2[3], baseR * sc});
            }
        }
    }
}

bool FoliageProceduralGrassStreamer::GenerateTileSync(const ScatterEnvironmentContext& env,
                                                      const std::vector<FoliageSpeciesRuntimeDesc>& palette,
                                                      const std::vector<CanopyOccluderDisc>& canopyDiscs,
                                                      std::int32_t tileX,
                                                      std::int32_t tileZ,
                                                      float tileSizeMeters,
                                                      std::uint32_t seedOffset,
                                                      ProceduralGrassTile& outTile) {
    outTile = ProceduralGrassTile{};
    outTile.TileX = tileX;
    outTile.TileZ = tileZ;
    outTile.TileSizeMeters = std::max(4.0f, tileSizeMeters);
    outTile.Resident = true;

    constexpr float kBucketSize = 8.0f;
    std::unordered_map<std::uint64_t, std::vector<CanopyOccluderDisc>> canopyBuckets;
    for (const auto& disc : canopyDiscs) {
        const auto bx = static_cast<std::int32_t>(std::floor(disc.X / kBucketSize));
        const auto bz = static_cast<std::int32_t>(std::floor(disc.Z / kBucketSize));
        canopyBuckets[PackTileKey(bx, bz)].push_back(disc);
    }

    const double originX = static_cast<double>(tileX) * static_cast<double>(outTile.TileSizeMeters);
    const double originZ = static_cast<double>(tileZ) * static_cast<double>(outTile.TileSizeMeters);
    const float tileArea = outTile.TileSizeMeters * outTile.TileSizeMeters;

    for (const auto& sp : palette) {
        if (!sp.IsProceduralOnly || sp.DensityPerSqM <= 0.0f) {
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

        std::uint64_t rngState =
            (static_cast<std::uint64_t>(static_cast<std::uint32_t>(tileX)) << 32u) ^
            static_cast<std::uint64_t>(static_cast<std::uint32_t>(tileZ)) ^
            HashStr(sp.SpeciesId) ^
            (static_cast<std::uint64_t>(seedOffset) * 0x9E3779B97F4A7C15ull);
        auto nextF = [&]() -> float {
            rngState = MixSeed64(rngState);
            return U64ToFloat01(rngState);
        };

        const std::uint32_t targetCount = static_cast<std::uint32_t>(
            std::min<float>(8000.0f, std::ceil(tileArea * sp.DensityPerSqM)));
        grp.Instances.reserve(targetCount);

        for (std::uint32_t i = 0u; i < targetCount; ++i) {
            const float u = nextF();
            const float v = nextF();
            const double wxD = originX + static_cast<double>(u) * static_cast<double>(outTile.TileSizeMeters);
            const double wzD = originZ + static_cast<double>(v) * static_cast<double>(outTile.TileSizeMeters);
            const float yaw = nextF() * kTwoPi;
            const float tScale = nextF();
            const float tAccept = nextF();

            ScatterGridSample sample{};
            if (!FoliageScatterEngine::EvaluateWorldPointD(env, wxD, wzD, sample) ||
                !sample.Valid || sample.IsHole || sample.ExcludedBySpline) {
                continue;
            }
            if (sample.Height < sp.MinHeight || sample.Height > sp.MaxHeight) {
                continue;
            }
            const float ny = std::clamp(sample.Normal[1], -1.0f, 1.0f);
            const float slopeDeg = std::acos(ny) * kRadToDeg;
            if (slopeDeg < sp.MinSlopeDeg || slopeDeg > sp.MaxSlopeDeg) {
                continue;
            }

            float maskWeight = 0.0f;
            for (std::size_t ch = 0; ch < 8u; ++ch) {
                maskWeight += sample.LayerWeights[ch] * sp.SplatLayerWeights[ch];
            }
            if (sp.FlowmapWeight > 0.0f) {
                maskWeight *= (1.0f - sp.FlowmapWeight) + sp.FlowmapWeight * sample.FlowWeight;
            }
            if (sp.NoiseClumpingScale > 0.0f && sp.NoiseClumpingStrength > 0.0f) {
                const float clump = FoliageScatterEngine::SampleClumpingNoise2D(
                    static_cast<float>(wxD), static_cast<float>(wzD), sp.NoiseClumpingScale);
                maskWeight *= (1.0f - sp.NoiseClumpingStrength) + sp.NoiseClumpingStrength * clump;
            }
            if (sp.ShadeTolerance < 0.999f && !canopyBuckets.empty() &&
                IsUnderCanopy(canopyBuckets, kBucketSize, static_cast<float>(wxD), static_cast<float>(wzD))) {
                maskWeight *= std::clamp(sp.ShadeTolerance, 0.0f, 1.0f);
            }
            if (maskWeight <= 0.02f || tAccept > std::clamp(maskWeight, 0.0f, 1.0f)) {
                continue;
            }

            const float loS = std::min(sp.MinScale, sp.MaxScale);
            const float hiS = std::max(sp.MinScale, sp.MaxScale);
            const float sc = loS + tScale * (hiS - loS);
            Kite::SDK::FoliageInstancePOD pod{};
            FoliageScatterEngine::BuildTransformRows(
                static_cast<float>(wxD), sample.Height, static_cast<float>(wzD),
                sample.Normal[0], sample.Normal[1], sample.Normal[2],
                sp.AlignToNormalBlend, yaw, sc, pod);
            pod.Seed = static_cast<std::uint32_t>(rngState >> 32u);
            pod.GroundColorTintRGBA8 = FoliageScatterEngine::PackRGBA8(
                sample.GroundAlbedoRGB[0], sample.GroundAlbedoRGB[1], sample.GroundAlbedoRGB[2], 1.0f);
            pod.ScaleBias = sc;
            pod.DensityAndMaskFlags =
                kFoliageInstanceFlagActive |
                (static_cast<std::uint32_t>(std::clamp(maskWeight, 0.0f, 1.0f) * 255.0f) << 8u);
            grp.Instances.push_back(pod);
        }
        grp.VisibilityBitmask.assign((grp.Instances.size() + 63u) / 64u, ~0ull);
        outTile.Species.push_back(std::move(grp));
    }
    return true;
}

void FoliageProceduralGrassStreamer::UpdateRing(NativeFoliageVolume& volume,
                                                const Kite::SDK::RuntimeServices* services,
                                                const Kite::SDK::ProceduralGeometryService* procGeo,
                                                std::uint64_t owner,
                                                const ScatterEnvironmentContext& env,
                                                double anchorX,
                                                double anchorZ,
                                                bool asyncWorkers,
                                                std::atomic<std::uint32_t>* outPendingJobs) {
    float maxRingRadius = 0.0f;
    for (const auto& sp : volume.SpeciesPalette) {
        if (sp.IsProceduralOnly && sp.DensityPerSqM > 0.0f) {
            maxRingRadius = std::max(maxRingRadius, std::max(8.0f, sp.ProceduralRingRadius));
        }
    }

    if (maxRingRadius <= 0.0f) {
        if (!volume.ProceduralGrassTiles.empty()) {
            for (auto& t : volume.ProceduralGrassTiles) {
                DestroyTileBatches(procGeo, owner, volume.SceneId, t);
            }
            volume.ProceduralGrassTiles.clear();
            ++volume.ContentRevision;
        }
        return;
    }

    constexpr float tileSize = kDefaultTileSizeMeters;
    const float evictRadius = maxRingRadius + tileSize;
    bool mutated = false;

    for (auto it = volume.ProceduralGrassTiles.begin(); it != volume.ProceduralGrassTiles.end();) {
        const double cx = (static_cast<double>(it->TileX) + 0.5) * static_cast<double>(tileSize);
        const double cz = (static_cast<double>(it->TileZ) + 0.5) * static_cast<double>(tileSize);
        const double dist = std::hypot(cx - anchorX, cz - anchorZ);
        if (dist > static_cast<double>(evictRadius)) {
            DestroyTileBatches(procGeo, owner, volume.SceneId, *it);
            it = volume.ProceduralGrassTiles.erase(it);
            mutated = true;
        } else {
            ++it;
        }
    }

    const auto minTx = static_cast<std::int32_t>(std::floor((anchorX - maxRingRadius) / tileSize));
    const auto maxTx = static_cast<std::int32_t>(std::floor((anchorX + maxRingRadius) / tileSize));
    const auto minTz = static_cast<std::int32_t>(std::floor((anchorZ - maxRingRadius) / tileSize));
    const auto maxTz = static_cast<std::int32_t>(std::floor((anchorZ + maxRingRadius) / tileSize));

    std::vector<CanopyOccluderDisc> canopyDiscs;
    bool collectedDiscs = false;

    for (std::int32_t tz = minTz; tz <= maxTz; ++tz) {
        for (std::int32_t tx = minTx; tx <= maxTx; ++tx) {
            const double cx = (static_cast<double>(tx) + 0.5) * static_cast<double>(tileSize);
            const double cz = (static_cast<double>(tz) + 0.5) * static_cast<double>(tileSize);
            if (std::hypot(cx - anchorX, cz - anchorZ) > static_cast<double>(maxRingRadius)) {
                continue;
            }
            const bool alreadyLoaded = std::any_of(
                volume.ProceduralGrassTiles.begin(), volume.ProceduralGrassTiles.end(),
                [tx, tz](const ProceduralGrassTile& t) { return t.TileX == tx && t.TileZ == tz && t.Resident; });
            if (alreadyLoaded) {
                continue;
            }
            if (!collectedDiscs) {
                CollectCanopyOccluders(volume.Cells, volume.SpeciesPalette, canopyDiscs);
                collectedDiscs = true;
            }

            if (asyncWorkers && services && services->SubmitJob && owner != 0ull && volume.SceneId != 0ull) {
                auto* job = new GrassAsyncJob{};
                job->Volume = &volume;
                job->VolumeAlive = volume.VolumeAlive;
                job->Env = env;
                job->Palette = volume.SpeciesPalette;
                job->CanopyDiscs = canopyDiscs;
                job->TileX = tx;
                job->TileZ = tz;
                job->TileSizeMeters = tileSize;
                job->SeedOffset = 1337u;
                job->PendingCounter = outPendingJobs;
                if (outPendingJobs) {
                    outPendingJobs->fetch_add(1u, std::memory_order_release);
                }
                if (!services->SubmitJob(services->User, owner, volume.SceneId,
                                         &GrassJobWork, &GrassJobComplete, job, &GrassJobDestroy)) {
                    if (outPendingJobs) {
                        outPendingJobs->fetch_sub(1u, std::memory_order_release);
                    }
                    delete job;
                }
            } else {
                ProceduralGrassTile tile{};
                if (GenerateTileSync(env, volume.SpeciesPalette, canopyDiscs, tx, tz, tileSize, 1337u, tile)) {
                    volume.ProceduralGrassTiles.push_back(std::move(tile));
                    mutated = true;
                }
            }
        }
    }

    if (mutated) {
        ++volume.ContentRevision;
    }
}

} // namespace KiteFoliage
