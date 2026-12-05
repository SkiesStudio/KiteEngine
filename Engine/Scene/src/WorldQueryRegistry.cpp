#include <Kite/WorldQueryRegistry.hpp>
#include <algorithm>
#include <mutex>
#include <tuple>
#include <vector>

namespace Kite {

    namespace {
        struct TerrainProviderEntry {
            uint64_t OwnerId = 0;
            uint64_t ProviderId = 0;
            WorldQueryRegistry::TerrainSurfaceProviderFn Fn;
        };

        struct SplineProviderEntry {
            uint64_t OwnerId = 0;
            uint64_t ProviderId = 0;
            WorldQueryRegistry::SplineAtDistanceFn AtDistanceFn;
            WorldQueryRegistry::SplineClosestPointFn ClosestFn;
        };

        struct FoliageProviderEntry {
            uint64_t OwnerId = 0;
            uint64_t ProviderId = 0;
            WorldQueryRegistry::FoliageFellProviderFn Fn;
        };

        std::mutex g_WorldQueryMutex;
        std::vector<TerrainProviderEntry> g_TerrainProviders;
        std::vector<SplineProviderEntry> g_SplineProviders;
        std::vector<FoliageProviderEntry> g_FoliageProviders;
    } // namespace

    bool WorldQueryRegistry::RegisterTerrainSurfaceProvider(uint64_t ownerId, uint64_t providerId,
                                                            TerrainSurfaceProviderFn fn) {
        if (!fn) return false;
        std::lock_guard<std::mutex> lock(g_WorldQueryMutex);
        for (auto& e : g_TerrainProviders) {
            if (e.OwnerId == ownerId && e.ProviderId == providerId) {
                e.Fn = std::move(fn);
                return true;
            }
        }
        g_TerrainProviders.push_back({ ownerId, providerId, std::move(fn) });
        return true;
    }

    bool WorldQueryRegistry::UnregisterTerrainSurfaceProvider(uint64_t ownerId, uint64_t providerId) {
        std::lock_guard<std::mutex> lock(g_WorldQueryMutex);
        const size_t before = g_TerrainProviders.size();
        std::erase_if(g_TerrainProviders, [&](const TerrainProviderEntry& e) {
            return e.OwnerId == ownerId && e.ProviderId == providerId;
        });
        return g_TerrainProviders.size() != before;
    }

    bool WorldQueryRegistry::RegisterSplineCurveProvider(uint64_t ownerId, uint64_t providerId,
                                                         SplineAtDistanceFn atDistFn,
                                                         SplineClosestPointFn closestFn) {
        if (!atDistFn || !closestFn) return false;
        std::lock_guard<std::mutex> lock(g_WorldQueryMutex);
        for (auto& e : g_SplineProviders) {
            if (e.OwnerId == ownerId && e.ProviderId == providerId) {
                e.AtDistanceFn = std::move(atDistFn);
                e.ClosestFn = std::move(closestFn);
                return true;
            }
        }
        g_SplineProviders.push_back({ ownerId, providerId, std::move(atDistFn), std::move(closestFn) });
        return true;
    }

    bool WorldQueryRegistry::UnregisterSplineCurveProvider(uint64_t ownerId, uint64_t providerId) {
        std::lock_guard<std::mutex> lock(g_WorldQueryMutex);
        const size_t before = g_SplineProviders.size();
        std::erase_if(g_SplineProviders, [&](const SplineProviderEntry& e) {
            return e.OwnerId == ownerId && e.ProviderId == providerId;
        });
        return g_SplineProviders.size() != before;
    }

    void WorldQueryRegistry::UnregisterAllProvidersForOwner(uint64_t ownerId) {
        std::lock_guard<std::mutex> lock(g_WorldQueryMutex);
        std::erase_if(g_TerrainProviders, [&](const TerrainProviderEntry& e) { return e.OwnerId == ownerId; });
        std::erase_if(g_SplineProviders, [&](const SplineProviderEntry& e) { return e.OwnerId == ownerId; });
        std::erase_if(g_FoliageProviders, [&](const FoliageProviderEntry& e) { return e.OwnerId == ownerId; });
    }

    bool WorldQueryRegistry::RegisterFoliageInteractionProvider(uint64_t ownerId, uint64_t providerId,
                                                                 FoliageFellProviderFn fn) {
        if (!fn) return false;
        std::lock_guard<std::mutex> lock(g_WorldQueryMutex);
        for (auto& e : g_FoliageProviders) {
            if (e.OwnerId == ownerId && e.ProviderId == providerId) {
                e.Fn = std::move(fn);
                return true;
            }
        }
        g_FoliageProviders.push_back({ ownerId, providerId, std::move(fn) });
        return true;
    }

    bool WorldQueryRegistry::UnregisterFoliageInteractionProvider(uint64_t ownerId, uint64_t providerId) {
        std::lock_guard<std::mutex> lock(g_WorldQueryMutex);
        const size_t before = g_FoliageProviders.size();
        std::erase_if(g_FoliageProviders, [&](const FoliageProviderEntry& e) {
            return e.OwnerId == ownerId && e.ProviderId == providerId;
        });
        return g_FoliageProviders.size() != before;
    }

    FoliageFellResult WorldQueryRegistry::FellFoliageInstance(uint64_t sceneId,
                                                               const glm::vec3& worldPos,
                                                               float searchRadius) {
        std::vector<FoliageProviderEntry> snapshot;
        {
            std::lock_guard<std::mutex> lock(g_WorldQueryMutex);
            snapshot = g_FoliageProviders;
        }
        std::sort(snapshot.begin(), snapshot.end(), [](const FoliageProviderEntry& a, const FoliageProviderEntry& b) {
            return std::tie(a.OwnerId, a.ProviderId) < std::tie(b.OwnerId, b.ProviderId);
        });
        for (const auto& provider : snapshot) {
            FoliageFellResult result{};
            if (provider.Fn && provider.Fn(sceneId, worldPos, searchRadius, result) && result.Felled) {
                return result;
            }
        }
        return {};
    }

    TerrainSurfaceSample WorldQueryRegistry::SampleTerrainSurface(uint64_t sceneId, float worldX, float worldZ) {
        std::vector<TerrainProviderEntry> snapshot;
        {
            std::lock_guard<std::mutex> lock(g_WorldQueryMutex);
            snapshot = g_TerrainProviders;
        }
        std::sort(snapshot.begin(), snapshot.end(), [](const TerrainProviderEntry& a, const TerrainProviderEntry& b) {
            return std::tie(a.OwnerId, a.ProviderId) < std::tie(b.OwnerId, b.ProviderId);
        });
        for (const auto& provider : snapshot) {
            TerrainSurfaceSample sample{};
            if (provider.Fn && provider.Fn(sceneId, worldX, worldZ, sample) && sample.Valid) {
                return sample;
            }
        }
        return {};
    }

    SplineQuerySample WorldQueryRegistry::SampleSplineAtDistance(uint64_t sceneId, uint64_t entityUuid, float distance) {
        std::vector<SplineProviderEntry> snapshot;
        {
            std::lock_guard<std::mutex> lock(g_WorldQueryMutex);
            snapshot = g_SplineProviders;
        }
        std::sort(snapshot.begin(), snapshot.end(), [](const SplineProviderEntry& a, const SplineProviderEntry& b) {
            return std::tie(a.OwnerId, a.ProviderId) < std::tie(b.OwnerId, b.ProviderId);
        });
        for (const auto& provider : snapshot) {
            SplineQuerySample sample{};
            if (provider.AtDistanceFn && provider.AtDistanceFn(sceneId, entityUuid, distance, sample) && sample.Valid) {
                return sample;
            }
        }
        return {};
    }

    SplineQuerySample WorldQueryRegistry::ClosestPointOnSpline(uint64_t sceneId, uint64_t entityUuid, const glm::vec3& worldPos) {
        std::vector<SplineProviderEntry> snapshot;
        {
            std::lock_guard<std::mutex> lock(g_WorldQueryMutex);
            snapshot = g_SplineProviders;
        }
        std::sort(snapshot.begin(), snapshot.end(), [](const SplineProviderEntry& a, const SplineProviderEntry& b) {
            return std::tie(a.OwnerId, a.ProviderId) < std::tie(b.OwnerId, b.ProviderId);
        });
        for (const auto& provider : snapshot) {
            SplineQuerySample sample{};
            if (provider.ClosestFn && provider.ClosestFn(sceneId, entityUuid, worldPos, sample) && sample.Valid) {
                return sample;
            }
        }
        return {};
    }

} // namespace Kite
