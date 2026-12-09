#include <Kite/WorldQueryRegistry.hpp>
#include <algorithm>
#include <memory>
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

        struct WaterProviderDEntry {
            uint64_t OwnerId = 0;
            uint64_t ProviderId = 0;
            WorldQueryRegistry::WaterSurfaceProviderDFn Fn;
            WorldQueryRegistry::WaterSurfaceBatchProviderDFn BatchFn;
        };

        std::mutex g_WorldQueryMutex;
        std::vector<TerrainProviderEntry> g_TerrainProviders;
        std::vector<TerrainProviderDEntry> g_TerrainProvidersD;
        std::vector<SplineProviderEntry> g_SplineProviders;
        std::vector<FoliageProviderEntry> g_FoliageProviders;
        std::vector<SplineExtProviderEntry> g_SplineExtProviders;
        std::vector<std::shared_ptr<const WaterProviderDEntry>> g_WaterProvidersD;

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
        std::erase_if(g_WaterProvidersD, [&](const std::shared_ptr<const WaterProviderDEntry>& e) {
            return !e || e->OwnerId == ownerId;
        });
    }

    bool WorldQueryRegistry::RegisterWaterSurfaceProviderD(uint64_t ownerId, uint64_t providerId,
                                                           WaterSurfaceProviderDFn fn,
                                                           WaterSurfaceBatchProviderDFn batchFn) {
        if (!fn && !batchFn) return false;
        auto record = std::make_shared<WaterProviderDEntry>(
            WaterProviderDEntry{ ownerId, providerId, std::move(fn), std::move(batchFn) });
        std::lock_guard<std::mutex> lock(g_WorldQueryMutex);
        bool replaced = false;
        for (auto& e : g_WaterProvidersD) {
            if (e && e->OwnerId == ownerId && e->ProviderId == providerId) {
                e = record;
                replaced = true;
                break;
            }
        }
        if (!replaced) {
            g_WaterProvidersD.push_back(std::move(record));
        }
        std::sort(g_WaterProvidersD.begin(), g_WaterProvidersD.end(),
                  [](const std::shared_ptr<const WaterProviderDEntry>& a,
                     const std::shared_ptr<const WaterProviderDEntry>& b) {
                      return std::tie(a->OwnerId, a->ProviderId) < std::tie(b->OwnerId, b->ProviderId);
                  });
        return true;
    }

    bool WorldQueryRegistry::UnregisterWaterSurfaceProvider(uint64_t ownerId, uint64_t providerId) {
        std::lock_guard<std::mutex> lock(g_WorldQueryMutex);
        const size_t before = g_WaterProvidersD.size();
        std::erase_if(g_WaterProvidersD, [&](const std::shared_ptr<const WaterProviderDEntry>& e) {
            return !e || (e->OwnerId == ownerId && e->ProviderId == providerId);
        });
        return g_WaterProvidersD.size() != before;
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

    WaterSurfaceSample WorldQueryRegistry::SampleWaterSurfaceD(uint64_t sceneId, double worldX, double worldZ) {
        thread_local std::vector<std::shared_ptr<const WaterProviderDEntry>> tlSnapshot;
        tlSnapshot.clear();
        {
            std::lock_guard<std::mutex> lock(g_WorldQueryMutex);
            tlSnapshot.assign(g_WaterProvidersD.begin(), g_WaterProvidersD.end());
        }
        WaterSurfaceSample best{};
        for (const auto& provider : tlSnapshot) {
            if (!provider) continue;
            WaterSurfaceSample sample{};
            if (provider->Fn && provider->Fn(sceneId, worldX, worldZ, sample) && sample.Valid) {
                // River (2) > Lake (1) > Volume (3) / Ocean (0) priority when multiple providers overlap
                const auto rank = [](uint8_t k) noexcept -> int {
                    if (k == 2u) return 3; // River
                    if (k == 1u) return 2; // Lake
                    if (k == 3u) return 1; // Volume
                    return 0;              // Ocean
                };
                if (!best.Valid || rank(sample.BodyKind) > rank(best.BodyKind)) {
                    best = sample;
                }
            }
        }
        tlSnapshot.clear();
        return best;
    }

    uint32_t WorldQueryRegistry::BatchSampleWaterSurfaceD(uint64_t sceneId,
                                                          const double* worldXZ2,
                                                          uint32_t count,
                                                          WaterSurfaceSample* outSamples) {
        if (!worldXZ2 || !outSamples || count == 0u) return 0u;
        for (uint32_t i = 0u; i < count; ++i) {
            outSamples[i] = WaterSurfaceSample{};
        }
        thread_local std::vector<std::shared_ptr<const WaterProviderDEntry>> tlSnapshot;
        tlSnapshot.clear();
        {
            std::lock_guard<std::mutex> lock(g_WorldQueryMutex);
            tlSnapshot.assign(g_WaterProvidersD.begin(), g_WaterProvidersD.end());
        }
        if (tlSnapshot.empty()) return 0u;

        if (tlSnapshot.size() == 1u && tlSnapshot[0] && tlSnapshot[0]->BatchFn) {
            const uint32_t res = tlSnapshot[0]->BatchFn(sceneId, worldXZ2, count, outSamples);
            tlSnapshot.clear();
            return res;
        }

        const auto rank = [](uint8_t k) noexcept -> int {
            if (k == 2u) return 3;
            if (k == 1u) return 2;
            if (k == 3u) return 1;
            return 0;
        };

        thread_local std::vector<WaterSurfaceSample> tlScratch;
        tlScratch.resize(count);
        for (const auto& provider : tlSnapshot) {
            if (!provider) continue;
            if (provider->BatchFn) {
                for (uint32_t i = 0u; i < count; ++i) tlScratch[i] = WaterSurfaceSample{};
                (void)provider->BatchFn(sceneId, worldXZ2, count, tlScratch.data());
                for (uint32_t i = 0u; i < count; ++i) {
                    if (tlScratch[i].Valid &&
                        (!outSamples[i].Valid || rank(tlScratch[i].BodyKind) > rank(outSamples[i].BodyKind))) {
                        outSamples[i] = tlScratch[i];
                    }
                }
            } else if (provider->Fn) {
                for (uint32_t i = 0u; i < count; ++i) {
                    WaterSurfaceSample sample{};
                    if (provider->Fn(sceneId,
                                     worldXZ2[static_cast<size_t>(i) * 2u + 0u],
                                     worldXZ2[static_cast<size_t>(i) * 2u + 1u],
                                     sample) && sample.Valid) {
                        if (!outSamples[i].Valid || rank(sample.BodyKind) > rank(outSamples[i].BodyKind)) {
                            outSamples[i] = sample;
                        }
                    }
                }
            }
        }
        tlSnapshot.clear();

        uint32_t validCount = 0u;
        for (uint32_t i = 0u; i < count; ++i) {
            if (outSamples[i].Valid) ++validCount;
        }
        return validCount;
    }

} // namespace Kite
