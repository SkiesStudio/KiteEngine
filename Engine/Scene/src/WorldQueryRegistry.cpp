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

        struct SplineExtProviderEntry {
            uint64_t OwnerId = 0;
            uint64_t ProviderId = 0;
            WorldQueryRegistry::SplineExtendedCallbacks Callbacks;
        };

        struct TerrainProviderDEntry {
            uint64_t OwnerId = 0;
            uint64_t ProviderId = 0;
            WorldQueryRegistry::TerrainSurfaceProviderDFn Fn;
        };

        std::mutex g_WorldQueryMutex;
        std::vector<TerrainProviderEntry> g_TerrainProviders;
        std::vector<TerrainProviderDEntry> g_TerrainProvidersD;
        std::vector<SplineProviderEntry> g_SplineProviders;
        std::vector<FoliageProviderEntry> g_FoliageProviders;
        std::vector<SplineExtProviderEntry> g_SplineExtProviders;

        template <typename Fn>
        bool InvokeSplineExt(Fn&& fn) {
            std::vector<SplineExtProviderEntry> snapshot;
            {
                std::lock_guard<std::mutex> lock(g_WorldQueryMutex);
                snapshot = g_SplineExtProviders;
            }
            std::sort(snapshot.begin(), snapshot.end(), [](const SplineExtProviderEntry& a, const SplineExtProviderEntry& b) {
                return std::tie(a.OwnerId, a.ProviderId) < std::tie(b.OwnerId, b.ProviderId);
            });
            for (const auto& entry : snapshot) {
                if (fn(entry.Callbacks)) return true;
            }
            return false;
        }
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

    bool WorldQueryRegistry::RegisterTerrainSurfaceProviderD(uint64_t ownerId, uint64_t providerId,
                                                             TerrainSurfaceProviderDFn fn) {
        if (!fn) return false;
        std::lock_guard<std::mutex> lock(g_WorldQueryMutex);
        for (auto& e : g_TerrainProvidersD) {
            if (e.OwnerId == ownerId && e.ProviderId == providerId) {
                e.Fn = std::move(fn);
                return true;
            }
        }
        g_TerrainProvidersD.push_back({ ownerId, providerId, std::move(fn) });
        return true;
    }

    bool WorldQueryRegistry::UnregisterTerrainSurfaceProvider(uint64_t ownerId, uint64_t providerId) {
        std::lock_guard<std::mutex> lock(g_WorldQueryMutex);
        const size_t before = g_TerrainProviders.size();
        const size_t beforeD = g_TerrainProvidersD.size();
        std::erase_if(g_TerrainProviders, [&](const TerrainProviderEntry& e) {
            return e.OwnerId == ownerId && e.ProviderId == providerId;
        });
        std::erase_if(g_TerrainProvidersD, [&](const TerrainProviderDEntry& e) {
            return e.OwnerId == ownerId && e.ProviderId == providerId;
        });
        return g_TerrainProviders.size() != before || g_TerrainProvidersD.size() != beforeD;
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
        std::erase_if(g_TerrainProvidersD, [&](const TerrainProviderDEntry& e) { return e.OwnerId == ownerId; });
        std::erase_if(g_SplineProviders, [&](const SplineProviderEntry& e) { return e.OwnerId == ownerId; });
        std::erase_if(g_FoliageProviders, [&](const FoliageProviderEntry& e) { return e.OwnerId == ownerId; });
        std::erase_if(g_SplineExtProviders, [&](const SplineExtProviderEntry& e) { return e.OwnerId == ownerId; });
    }

    bool WorldQueryRegistry::RegisterSplineExtendedProvider(uint64_t ownerId, uint64_t providerId,
                                                            SplineExtendedCallbacks callbacks) {
        std::lock_guard<std::mutex> lock(g_WorldQueryMutex);
        for (auto& e : g_SplineExtProviders) {
            if (e.OwnerId == ownerId && e.ProviderId == providerId) {
                e.Callbacks = std::move(callbacks);
                return true;
            }
        }
        g_SplineExtProviders.push_back({ ownerId, providerId, std::move(callbacks) });
        return true;
    }

    bool WorldQueryRegistry::UnregisterSplineExtendedProvider(uint64_t ownerId, uint64_t providerId) {
        std::lock_guard<std::mutex> lock(g_WorldQueryMutex);
        const size_t before = g_SplineExtProviders.size();
        std::erase_if(g_SplineExtProviders, [&](const SplineExtProviderEntry& e) {
            return e.OwnerId == ownerId && e.ProviderId == providerId;
        });
        return g_SplineExtProviders.size() != before;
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

    TerrainSurfaceSample WorldQueryRegistry::SampleTerrainSurfaceD(uint64_t sceneId, double worldX, double worldZ) {
        std::vector<TerrainProviderDEntry> snapshotD;
        {
            std::lock_guard<std::mutex> lock(g_WorldQueryMutex);
            snapshotD = g_TerrainProvidersD;
        }
        std::sort(snapshotD.begin(), snapshotD.end(), [](const TerrainProviderDEntry& a, const TerrainProviderDEntry& b) {
            return std::tie(a.OwnerId, a.ProviderId) < std::tie(b.OwnerId, b.ProviderId);
        });
        for (const auto& provider : snapshotD) {
            TerrainSurfaceSample sample{};
            if (provider.Fn && provider.Fn(sceneId, worldX, worldZ, sample) && sample.Valid) {
                return sample;
            }
        }
        return SampleTerrainSurface(sceneId, static_cast<float>(worldX), static_cast<float>(worldZ));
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

    float WorldQueryRegistry::GetSplineLength(uint64_t sceneId, uint64_t entityUuid) {
        float outLen = 0.0f;
        (void)InvokeSplineExt([&](const SplineExtendedCallbacks& cb) {
            return cb.GetLength && cb.GetLength(sceneId, entityUuid, outLen);
        });
        return outLen;
    }

    SplineQuerySample WorldQueryRegistry::SampleSplineAtParam(uint64_t sceneId, uint64_t entityUuid, float t01) {
        SplineQuerySample sample{};
        if (InvokeSplineExt([&](const SplineExtendedCallbacks& cb) {
                return cb.SampleAtParam && cb.SampleAtParam(sceneId, entityUuid, t01, sample) && sample.Valid;
            })) {
            return sample;
        }
        return {};
    }

    uint32_t WorldQueryRegistry::GetSplinePointCount(uint64_t sceneId, uint64_t entityUuid) {
        uint32_t count = 0u;
        (void)InvokeSplineExt([&](const SplineExtendedCallbacks& cb) {
            return cb.GetPointCount && cb.GetPointCount(sceneId, entityUuid, count);
        });
        return count;
    }

    SplineControlPointQuery WorldQueryRegistry::GetSplineControlPoint(uint64_t sceneId, uint64_t entityUuid, uint32_t index) {
        SplineControlPointQuery pt{};
        if (InvokeSplineExt([&](const SplineExtendedCallbacks& cb) {
                return cb.GetControlPoint && cb.GetControlPoint(sceneId, entityUuid, index, pt) && pt.Valid;
            })) {
            return pt;
        }
        return {};
    }

    float WorldQueryRegistry::SampleSplineAttribute(uint64_t sceneId, uint64_t entityUuid,
                                                    uint32_t attrIndex, float distance, float defaultValue) {
        float val = defaultValue;
        (void)InvokeSplineExt([&](const SplineExtendedCallbacks& cb) {
            return cb.SampleAttribute && cb.SampleAttribute(sceneId, entityUuid, attrIndex, distance, val);
        });
        return val;
    }

    bool WorldQueryRegistry::ClearSplinePoints(uint64_t sceneId, uint64_t entityUuid) {
        return InvokeSplineExt([&](const SplineExtendedCallbacks& cb) {
            return cb.ClearPoints && cb.ClearPoints(sceneId, entityUuid);
        });
    }

    bool WorldQueryRegistry::AddSplinePoint(uint64_t sceneId, uint64_t entityUuid,
                                            const glm::vec3& localPos, float width, float rollDeg) {
        return InvokeSplineExt([&](const SplineExtendedCallbacks& cb) {
            return cb.AddPoint && cb.AddPoint(sceneId, entityUuid, localPos, width, rollDeg);
        });
    }

    bool WorldQueryRegistry::SetSplinePoint(uint64_t sceneId, uint64_t entityUuid, uint32_t index,
                                            const glm::vec3& localPos, float width, float rollDeg) {
        return InvokeSplineExt([&](const SplineExtendedCallbacks& cb) {
            return cb.SetPoint && cb.SetPoint(sceneId, entityUuid, index, localPos, width, rollDeg);
        });
    }

    bool WorldQueryRegistry::RebuildSpline(uint64_t sceneId, uint64_t entityUuid) {
        return InvokeSplineExt([&](const SplineExtendedCallbacks& cb) {
            return cb.RebuildSpline && cb.RebuildSpline(sceneId, entityUuid);
        });
    }

} // namespace Kite
