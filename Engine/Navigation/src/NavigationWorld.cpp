#include <Kite/Navigation/NavigationWorld.hpp>
#include <Kite/Navigation/NavMeshTileCache.hpp>
#include <Kite/MemoryTelemetry.hpp>
#include <Kite/Profiler.hpp>
#include "NavInternal.hpp"

#include <DetourCrowd.h>
#include <DetourNavMesh.h>
#include <DetourNavMeshQuery.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>
#include <limits>
#include <mutex>
#include <random>
#include <shared_mutex>
#include <unordered_map>

namespace Kite::Navigation {

    namespace {

        std::atomic<uint64_t> s_GlobalNavigationResidentBytes{0};

        void UpdateGlobalNavigationTelemetry(uint64_t& lastReportedForWorld, uint64_t newWorldBytes) noexcept {
            if (newWorldBytes == lastReportedForWorld) {
                return;
            }
            if (newWorldBytes >= lastReportedForWorld) {
                s_GlobalNavigationResidentBytes.fetch_add(newWorldBytes - lastReportedForWorld, std::memory_order_relaxed);
            } else {
                const uint64_t diff = lastReportedForWorld - newWorldBytes;
                uint64_t cur = s_GlobalNavigationResidentBytes.load(std::memory_order_relaxed);
                for (;;) {
                    const uint64_t next = (cur >= diff) ? (cur - diff) : 0ull;
                    if (s_GlobalNavigationResidentBytes.compare_exchange_weak(
                            cur, next, std::memory_order_relaxed, std::memory_order_relaxed)) {
                        break;
                    }
                }
            }
            lastReportedForWorld = newWorldBytes;
            const uint32_t domainId = Kite::MemoryTelemetryRegistry::Get().RegisterCustomDomain(
                "NavigationTiles",
                Kite::MemoryDomainKind::PhysicalBacking);
            Kite::MemoryTelemetryRegistry::Get().SetGauge(
                domainId,
                s_GlobalNavigationResidentBytes.load(std::memory_order_relaxed));
        }

        thread_local std::mt19937 t_NavRng{0x9E3779B9u};

        float ThreadLocalFrand() noexcept {
            const float val = std::generate_canonical<float, 24>(t_NavRng);
            return std::min(val, 0.99999988f);
        }

        [[nodiscard]] bool PointInAABB(const glm::vec3& p, const glm::vec3& bmin, const glm::vec3& bmax, float eps = 1e-3f) noexcept {
            return p.x >= bmin.x - eps && p.x <= bmax.x + eps &&
                   p.y >= bmin.y - eps && p.y <= bmax.y + eps &&
                   p.z >= bmin.z - eps && p.z <= bmax.z + eps;
        }

        [[nodiscard]] float DistSqrToAABB(const glm::vec3& p, const glm::vec3& bmin, const glm::vec3& bmax) noexcept {
            float d2 = 0.0f;
            for (int i = 0; i < 3; ++i) {
                const float v = p[i];
                if (v < bmin[i]) {
                    const float d = bmin[i] - v;
                    d2 += d * d;
                } else if (v > bmax[i]) {
                    const float d = v - bmax[i];
                    d2 += d * d;
                }
            }
            return d2;
        }

        [[nodiscard]] bool AABBOverlapObstacle(const glm::vec3& bmin, const glm::vec3& bmax, const NavObstacleDesc& d) noexcept {
            const float pad = 2.0f;
            glm::vec3 omin{0.0f};
            glm::vec3 omax{0.0f};
            if (d.Shape == NavObstacleShape::Cylinder) {
                omin = glm::vec3{d.Position.x - d.Radius, d.Position.y, d.Position.z - d.Radius};
                omax = glm::vec3{d.Position.x + d.Radius, d.Position.y + d.Height, d.Position.z + d.Radius};
            } else {
                const float rXZ = 1.42f * std::max(d.HalfExtents.x, d.HalfExtents.z);
                omin = glm::vec3{d.Position.x - rXZ, d.Position.y - d.HalfExtents.y, d.Position.z - rXZ};
                omax = glm::vec3{d.Position.x + rXZ, d.Position.y + d.HalfExtents.y, d.Position.z + rXZ};
            }
            return omax.x >= bmin.x - pad && omin.x <= bmax.x + pad &&
                   omax.y >= bmin.y - pad && omin.y <= bmax.y + pad &&
                   omax.z >= bmin.z - pad && omin.z <= bmax.z + pad;
        }

        [[nodiscard]] uint32_t ColorForArea(uint8_t area) noexcept {
            switch (static_cast<NavAreaId>(area)) {
                case NavAreaId::Null:     return 0xFF555555u;
                case NavAreaId::Walkable: return 0xFF66EE66u;
                case NavAreaId::Road:     return 0xFFE5E5E5u;
                case NavAreaId::Grass:    return 0xFF44BB55u;
                case NavAreaId::Mud:      return 0xFF3377AAu;
                case NavAreaId::Water:    return 0xFFFF9933u;
                case NavAreaId::Jump:     return 0xFF33EEFFu;
                case NavAreaId::Door:     return 0xFFEE66EEu;
                default:                  return 0xFFAAFF88u;
            }
        }

        void ToDtCrowdParams(const NavCrowdAgentParams& in, dtCrowdAgentParams& out) noexcept {
            std::memset(&out, 0, sizeof(out));
            out.radius = std::max(0.05f, in.Radius);
            out.height = std::max(0.1f, in.Height);
            out.maxAcceleration = std::max(0.1f, in.MaxAcceleration);
            out.maxSpeed = std::max(0.0f, in.MaxSpeed);
            out.collisionQueryRange = std::max(out.radius * 2.0f, in.CollisionQueryRange);
            out.pathOptimizationRange = std::max(out.radius * 4.0f, in.PathOptimizationRange);
            out.separationWeight = std::max(0.0f, in.SeparationWeight);
            out.obstacleAvoidanceType = std::min<uint8_t>(in.ObstacleAvoidanceType, 7u);
            out.queryFilterType = std::min<uint8_t>(in.QueryFilterType, 15u);
            out.updateFlags = 0;
            if (in.AnticipateTurns)    out.updateFlags |= DT_CROWD_ANTICIPATE_TURNS;
            if (in.OptimizeVisibility) out.updateFlags |= DT_CROWD_OPTIMIZE_VIS;
            if (in.OptimizeTopology)   out.updateFlags |= DT_CROWD_OPTIMIZE_TOPO;
            if (in.ObstacleAvoidance)  out.updateFlags |= DT_CROWD_OBSTACLE_AVOIDANCE;
            if (in.Separation)         out.updateFlags |= DT_CROWD_SEPARATION;
            out.userData = nullptr;
        }

        struct NavLayerRuntime {
            uint32_t AgentTypeId = 0;
            uint32_t MaxAgents = 256;
            float MaxAgentRadius = 0.5f;
            std::array<float, 64> DefaultAreaCosts{};
            NavMeshTileCache TileCache;

            mutable std::mutex QueryPoolMutex;
            mutable std::vector<dtNavMeshQuery*> QueryPool;

            dtCrowd* Crowd = nullptr;

            ~NavLayerRuntime() {
                ReleasePools();
                if (Crowd) {
                    dtFreeCrowd(Crowd);
                    Crowd = nullptr;
                }
            }

            void ReleasePools() {
                std::lock_guard lock(QueryPoolMutex);
                for (dtNavMeshQuery* q : QueryPool) {
                    dtFreeNavMeshQuery(q);
                }
                QueryPool.clear();
            }

            dtNavMeshQuery* AcquireQuery() const {
                dtNavMesh* nav = NavMeshTileCacheInternal::GetDtNavMesh(TileCache);
                if (!nav) {
                    return nullptr;
                }
                {
                    std::lock_guard lock(QueryPoolMutex);
                    if (!QueryPool.empty()) {
                        dtNavMeshQuery* q = QueryPool.back();
                        QueryPool.pop_back();
                        return q;
                    }
                }
                dtNavMeshQuery* q = dtAllocNavMeshQuery();
                if (!q) {
                    return nullptr;
                }
                if (dtStatusFailed(q->init(nav, 2048))) {
                    dtFreeNavMeshQuery(q);
                    return nullptr;
                }
                return q;
            }

            void ReturnQuery(dtNavMeshQuery* q) const {
                if (!q) {
                    return;
                }
                std::lock_guard lock(QueryPoolMutex);
                if (QueryPool.size() < 64u) {
                    QueryPool.push_back(q);
                } else {
                    dtFreeNavMeshQuery(q);
                }
            }

            bool EnsureCrowdInitialized() {
                if (Crowd) {
                    return true;
                }
                dtNavMesh* nav = NavMeshTileCacheInternal::GetDtNavMesh(TileCache);
                if (!nav) {
                    return false;
                }
                Crowd = dtAllocCrowd();
                if (!Crowd) {
                    return false;
                }
                const int maxAgents = static_cast<int>(std::clamp(MaxAgents, 1u, 4096u));
                const float maxRad = std::max(0.25f, MaxAgentRadius);
                if (!Crowd->init(maxAgents, maxRad, nav)) {
                    dtFreeCrowd(Crowd);
                    Crowd = nullptr;
                    return false;
                }
                if (dtQueryFilter* filter = Crowd->getEditableFilter(0)) {
                    for (int i = 0; i < DT_MAX_AREAS; ++i) {
                        filter->setAreaCost(i, DefaultAreaCosts[static_cast<size_t>(i)]);
                    }
                    filter->setIncludeFlags(NavPolyFlag_All);
                    filter->setExcludeFlags(NavPolyFlag_Disabled);
                }
                return true;
            }
        };

        struct ScopedQueryGuard {
            const NavLayerRuntime* Layer = nullptr;
            dtNavMeshQuery* Query = nullptr;

            explicit ScopedQueryGuard(const NavLayerRuntime* layer)
                : Layer(layer), Query(layer ? layer->AcquireQuery() : nullptr) {}

            ~ScopedQueryGuard() {
                if (Layer && Query) {
                    Layer->ReturnQuery(Query);
                }
            }

            ScopedQueryGuard(const ScopedQueryGuard&) = delete;
            ScopedQueryGuard& operator=(const ScopedQueryGuard&) = delete;
        };

        struct MountedVolume {
            NavVolumeMountDesc Desc;
            std::vector<NavOffMeshLinkInput> OffMeshLinks;
            std::unordered_map<uint32_t, std::unique_ptr<NavLayerRuntime>> Layers;
        };

        struct CrowdSlotRef {
            uint64_t VolumeId = 0;
            uint32_t AgentTypeId = 0;
            int CrowdIndex = -1;
        };

    } // namespace

    struct NavigationWorld::Impl {
        mutable std::shared_mutex WorldMutex;
        std::unordered_map<uint64_t, MountedVolume> Volumes;
        std::unordered_map<uint64_t, NavObstacleDesc> GlobalObstacles;

        NavCrowdAgentHandle NextCrowdHandle = 1;
        std::unordered_map<NavCrowdAgentHandle, CrowdSlotRef> CrowdHandles;

        mutable std::atomic<uint64_t> ReportedTelemetryBytes{0};

        ~Impl() {
            ClearUnlocked();
        }

        void RefreshTelemetryUnlocked() const noexcept {
            uint64_t total = 0;
            for (const auto& [_, vol] : Volumes) {
                for (const auto& [__, layer] : vol.Layers) {
                    total += layer->TileCache.GetResidentMemoryBytes();
                }
            }
            uint64_t last = ReportedTelemetryBytes.exchange(total, std::memory_order_acq_rel);
            UpdateGlobalNavigationTelemetry(last, total);
        }

        void ClearUnlocked() {
            CrowdHandles.clear();
            Volumes.clear();
            GlobalObstacles.clear();
            RefreshTelemetryUnlocked();
        }

        [[nodiscard]] std::vector<const NavLayerRuntime*> CollectCandidateLayers(uint32_t agentTypeId,
                                                                                 const glm::vec3& point,
                                                                                 bool hasPoint) const {
            struct Candidate {
                const NavLayerRuntime* Layer = nullptr;
                bool Contains = false;
                float DistSqr = 0.0f;
                int32_t Priority = 0;
                uint64_t VolumeId = 0;
            };
            std::vector<Candidate> cands;
            cands.reserve(Volumes.size());

            for (const auto& [volId, vol] : Volumes) {
                const auto layerIt = vol.Layers.find(agentTypeId);
                if (layerIt == vol.Layers.end() || !layerIt->second->TileCache.IsInitialized()) {
                    continue;
                }
                Candidate c;
                c.Layer = layerIt->second.get();
                c.Contains = hasPoint ? PointInAABB(point, vol.Desc.BoundsMin, vol.Desc.BoundsMax) : true;
                c.DistSqr = hasPoint ? DistSqrToAABB(point, vol.Desc.BoundsMin, vol.Desc.BoundsMax) : 0.0f;
                c.Priority = vol.Desc.Priority;
                c.VolumeId = volId;
                cands.push_back(c);
            }

            std::sort(cands.begin(), cands.end(), [](const Candidate& a, const Candidate& b) {
                if (a.Contains != b.Contains) {
                    return a.Contains > b.Contains;
                }
                if (!a.Contains && std::abs(a.DistSqr - b.DistSqr) > 1e-4f) {
                    return a.DistSqr < b.DistSqr;
                }
                if (a.Priority != b.Priority) {
                    return a.Priority > b.Priority;
                }
                return a.VolumeId < b.VolumeId;
            });

            std::vector<const NavLayerRuntime*> result;
            result.reserve(cands.size());
            for (const auto& c : cands) {
                result.push_back(c.Layer);
            }
            return result;
        }

        [[nodiscard]] std::vector<MountedVolume*> CollectCandidateVolumesMutable(uint32_t agentTypeId,
                                                                                 const glm::vec3& point) {
            struct Candidate {
                MountedVolume* Vol = nullptr;
                bool Contains = false;
                float DistSqr = 0.0f;
                int32_t Priority = 0;
                uint64_t VolumeId = 0;
            };
            std::vector<Candidate> cands;
            for (auto& [volId, vol] : Volumes) {
                const auto layerIt = vol.Layers.find(agentTypeId);
                if (layerIt == vol.Layers.end() || !layerIt->second->TileCache.IsInitialized()) {
                    continue;
                }
                Candidate c;
                c.Vol = &vol;
                c.Contains = PointInAABB(point, vol.Desc.BoundsMin, vol.Desc.BoundsMax);
                c.DistSqr = DistSqrToAABB(point, vol.Desc.BoundsMin, vol.Desc.BoundsMax);
                c.Priority = vol.Desc.Priority;
                c.VolumeId = volId;
                cands.push_back(c);
            }
            std::sort(cands.begin(), cands.end(), [](const Candidate& a, const Candidate& b) {
                if (a.Contains != b.Contains) {
                    return a.Contains > b.Contains;
                }
                if (!a.Contains && std::abs(a.DistSqr - b.DistSqr) > 1e-4f) {
                    return a.DistSqr < b.DistSqr;
                }
                if (a.Priority != b.Priority) {
                    return a.Priority > b.Priority;
                }
                return a.VolumeId < b.VolumeId;
            });

            std::vector<MountedVolume*> result;
            result.reserve(cands.size());
            for (const auto& c : cands) {
                result.push_back(c.Vol);
            }
            return result;
        }
    };

    NavigationWorld::NavigationWorld()
        : m_Impl(std::make_unique<Impl>()) {}

    NavigationWorld::~NavigationWorld() = default;
    NavigationWorld::NavigationWorld(NavigationWorld&&) noexcept = default;
    NavigationWorld& NavigationWorld::operator=(NavigationWorld&&) noexcept = default;

    bool NavigationWorld::MountVolume(const NavVolumeMountDesc& desc,
                                      const NavMeshAssetData& assetData,
                                      std::string* outError) {
        std::unique_lock lock(m_Impl->WorldMutex);

        // Remove any previous crowd handles belonging to this volume.
        for (auto it = m_Impl->CrowdHandles.begin(); it != m_Impl->CrowdHandles.end();) {
            if (it->second.VolumeId == desc.VolumeId) {
                it = m_Impl->CrowdHandles.erase(it);
            } else {
                ++it;
            }
        }
        m_Impl->Volumes.erase(desc.VolumeId);

        MountedVolume vol;
        vol.Desc = desc;
        if (glm::all(glm::equal(vol.Desc.BoundsMin, vol.Desc.BoundsMax))) {
            vol.Desc.BoundsMin = glm::vec3{
                assetData.Meta.BoundsMin[0],
                assetData.Meta.BoundsMin[1],
                assetData.Meta.BoundsMin[2]
            };
            vol.Desc.BoundsMax = glm::vec3{
                assetData.Meta.BoundsMax[0],
                assetData.Meta.BoundsMax[1],
                assetData.Meta.BoundsMax[2]
            };
        } else {
            const glm::vec3 bmin = glm::min(desc.BoundsMin, desc.BoundsMax);
            const glm::vec3 bmax = glm::max(desc.BoundsMin, desc.BoundsMax);
            vol.Desc.BoundsMin = bmin;
            vol.Desc.BoundsMax = bmax;
        }
        vol.OffMeshLinks = assetData.OffMeshLinks;

        for (const auto& layerData : assetData.Layers) {
            auto runtime = std::make_unique<NavLayerRuntime>();
            runtime->AgentTypeId = layerData.AgentTypeId;
            runtime->DefaultAreaCosts = assetData.DefaultAreaCosts;

            uint32_t maxAgents = 256;
            float maxRad = std::max(0.25f, layerData.WalkableRadius);
            for (const auto& prof : assetData.Profiles) {
                if (prof.AgentTypeId == layerData.AgentTypeId) {
                    maxAgents = std::max(1u, prof.MaxAgents);
                    maxRad = std::max(maxRad, prof.Radius);
                    break;
                }
            }
            runtime->MaxAgents = maxAgents;
            runtime->MaxAgentRadius = maxRad;

            if (!runtime->TileCache.InitializeFromLayer(layerData, assetData.OffMeshLinks, outError)) {
                m_Impl->RefreshTelemetryUnlocked();
                return false;
            }

            // Re-apply currently registered dynamic obstacles that overlap this volume.
            for (const auto& [obsId, obsDesc] : m_Impl->GlobalObstacles) {
                if (AABBOverlapObstacle(vol.Desc.BoundsMin, vol.Desc.BoundsMax, obsDesc)) {
                    runtime->TileCache.AddOrUpdateObstacle(obsId, obsDesc);
                }
            }

            vol.Layers[layerData.AgentTypeId] = std::move(runtime);
        }

        m_Impl->Volumes.emplace(desc.VolumeId, std::move(vol));
        m_Impl->RefreshTelemetryUnlocked();
        return true;
    }

    bool NavigationWorld::UnmountVolume(uint64_t volumeId) {
        std::unique_lock lock(m_Impl->WorldMutex);
        for (auto it = m_Impl->CrowdHandles.begin(); it != m_Impl->CrowdHandles.end();) {
            if (it->second.VolumeId == volumeId) {
                it = m_Impl->CrowdHandles.erase(it);
            } else {
                ++it;
            }
        }
        const bool removed = m_Impl->Volumes.erase(volumeId) > 0;
        if (removed) {
            m_Impl->RefreshTelemetryUnlocked();
        }
        return removed;
    }

    bool NavigationWorld::ReplaceVolumeLayerTiles(uint64_t volumeId,
                                                  uint32_t agentTypeId,
                                                  std::span<const NavBakeTileData> tiles,
                                                  std::string* outError) {
        std::unique_lock lock(m_Impl->WorldMutex);
        auto volIt = m_Impl->Volumes.find(volumeId);
        if (volIt == m_Impl->Volumes.end()) {
            if (outError) *outError = "Volume not mounted";
            return false;
        }
        auto layerIt = volIt->second.Layers.find(agentTypeId);
        if (layerIt == volIt->second.Layers.end()) {
            if (outError) *outError = "Agent layer not found in mounted volume";
            return false;
        }
        layerIt->second->ReleasePools();
        const bool ok = layerIt->second->TileCache.ReplaceTiles(tiles, outError);
        m_Impl->RefreshTelemetryUnlocked();
        return ok;
    }

    void NavigationWorld::Clear() {
        std::unique_lock lock(m_Impl->WorldMutex);
        m_Impl->ClearUnlocked();
    }

    size_t NavigationWorld::GetMountedVolumeCount() const noexcept {
        std::shared_lock lock(m_Impl->WorldMutex);
        return m_Impl->Volumes.size();
    }

    size_t NavigationWorld::GetActiveCrowdAgentCount() const noexcept {
        std::shared_lock lock(m_Impl->WorldMutex);
        return m_Impl->CrowdHandles.size();
    }

    uint64_t NavigationWorld::GetTotalResidentMemoryBytes() const noexcept {
        std::shared_lock lock(m_Impl->WorldMutex);
        uint64_t total = 0;
        for (const auto& [_, vol] : m_Impl->Volumes) {
            for (const auto& [__, layer] : vol.Layers) {
                total += layer->TileCache.GetResidentMemoryBytes();
            }
        }
        return total;
    }

    void NavigationWorld::AddOrUpdateObstacle(uint64_t obstacleId, const NavObstacleDesc& desc) {
        std::unique_lock lock(m_Impl->WorldMutex);
        m_Impl->GlobalObstacles[obstacleId] = desc;
        for (auto& [_, vol] : m_Impl->Volumes) {
            if (AABBOverlapObstacle(vol.Desc.BoundsMin, vol.Desc.BoundsMax, desc)) {
                for (auto& [__, layer] : vol.Layers) {
                    layer->TileCache.AddOrUpdateObstacle(obstacleId, desc);
                }
            } else {
                for (auto& [__, layer] : vol.Layers) {
                    layer->TileCache.RemoveObstacle(obstacleId);
                }
            }
        }
    }

    void NavigationWorld::RemoveObstacle(uint64_t obstacleId) {
        std::unique_lock lock(m_Impl->WorldMutex);
        m_Impl->GlobalObstacles.erase(obstacleId);
        for (auto& [_, vol] : m_Impl->Volumes) {
            for (auto& [__, layer] : vol.Layers) {
                layer->TileCache.RemoveObstacle(obstacleId);
            }
        }
    }

    NavTileUpdateStats NavigationWorld::TickTileUpdates(float dt, uint32_t maxTileRebuildsPerTick) {
        KITE_PROFILE_SCOPE_CAT("NavigationWorld::TickTileUpdates", "Navigation");
        std::unique_lock lock(m_Impl->WorldMutex);

        NavTileUpdateStats totalStats;
        totalStats.UpToDate = true;

        std::vector<uint64_t> volOrder;
        volOrder.reserve(m_Impl->Volumes.size());
        for (const auto& [volId, _] : m_Impl->Volumes) {
            volOrder.push_back(volId);
        }
        std::sort(volOrder.begin(), volOrder.end());

        uint32_t remainingBudget = maxTileRebuildsPerTick;
        for (uint64_t volId : volOrder) {
            auto& vol = m_Impl->Volumes.at(volId);
            std::vector<uint32_t> layerIds;
            layerIds.reserve(vol.Layers.size());
            for (const auto& [aid, _] : vol.Layers) {
                layerIds.push_back(aid);
            }
            std::sort(layerIds.begin(), layerIds.end());

            for (uint32_t aid : layerIds) {
                auto& layer = vol.Layers.at(aid);
                const NavTileUpdateStats st = layer->TileCache.TickUpdates(dt, remainingBudget);
                totalStats.RebuiltTiles += st.RebuiltTiles;
                totalStats.PendingRebuilds += st.PendingRebuilds;
                totalStats.UpToDate = totalStats.UpToDate && st.UpToDate;
                if (remainingBudget >= st.RebuiltTiles) {
                    remainingBudget -= st.RebuiltTiles;
                } else {
                    remainingBudget = 0;
                }
            }
        }

        m_Impl->RefreshTelemetryUnlocked();
        return totalStats;
    }

    NavPathResult NavigationWorld::FindPath(uint32_t agentTypeId,
                                            const glm::vec3& start,
                                            const glm::vec3& end,
                                            const NavQueryFilter& filter,
                                            const glm::vec3& halfExtents) const {
        KITE_PROFILE_SCOPE_CAT("NavigationWorld::FindPath", "Navigation");
        std::shared_lock lock(m_Impl->WorldMutex);

        NavPathResult result;
        const auto candidates = m_Impl->CollectCandidateLayers(agentTypeId, start, true);
        if (candidates.empty()) {
            result.Status = NavPathStatus::Unavailable;
            return result;
        }

        dtQueryFilter dtFilter;
        FillDtQueryFilter(filter, dtFilter);
        const float sPos[3] = {start.x, start.y, start.z};
        const float ePos[3] = {end.x, end.y, end.z};
        const float ext[3] = {halfExtents.x, halfExtents.y, halfExtents.z};

        for (const NavLayerRuntime* layer : candidates) {
            ScopedQueryGuard guard(layer);
            if (!guard.Query) {
                continue;
            }

            dtPolyRef startRef = 0;
            dtPolyRef endRef = 0;
            float startNearest[3]{};
            float endNearest[3]{};
            guard.Query->findNearestPoly(sPos, ext, &dtFilter, &startRef, startNearest);
            if (startRef == 0) {
                continue;
            }

            guard.Query->findNearestPoly(ePos, ext, &dtFilter, &endRef, endNearest);
            if (endRef == 0) {
                result.Status = NavPathStatus::Failed;
                return result;
            }

            constexpr int kMaxPolys = 2048;
            std::vector<dtPolyRef> polyBuf(kMaxPolys);
            int polyCount = 0;
            const dtStatus pathStatus = guard.Query->findPath(
                startRef, endRef, startNearest, endNearest, &dtFilter, polyBuf.data(), &polyCount, kMaxPolys);
            if (dtStatusFailed(pathStatus) || polyCount <= 0) {
                result.Status = NavPathStatus::Failed;
                return result;
            }

            const bool isPartial = dtStatusDetail(pathStatus, DT_PARTIAL_RESULT) || (polyBuf[polyCount - 1] != endRef);
            float straightEnd[3]{ endNearest[0], endNearest[1], endNearest[2] };
            if (isPartial) {
                guard.Query->closestPointOnPoly(polyBuf[polyCount - 1], endNearest, straightEnd, nullptr);
            }

            constexpr int kMaxStraight = 2048;
            std::vector<float> pts(static_cast<size_t>(kMaxStraight) * 3u);
            std::vector<unsigned char> pFlags(kMaxStraight);
            std::vector<dtPolyRef> pRefs(kMaxStraight);
            int straightCount = 0;
            const dtStatus straightStatus = guard.Query->findStraightPath(
                startNearest, straightEnd, polyBuf.data(), polyCount,
                pts.data(), pFlags.data(), pRefs.data(), &straightCount, kMaxStraight,
                DT_STRAIGHTPATH_AREA_CROSSINGS);
            if (dtStatusFailed(straightStatus) || straightCount <= 0) {
                result.Status = NavPathStatus::Failed;
                return result;
            }

            result.Status = isPartial ? NavPathStatus::Partial : NavPathStatus::Success;
            result.Points.reserve(static_cast<size_t>(straightCount));
            result.PointFlags.reserve(static_cast<size_t>(straightCount));
            for (int i = 0; i < straightCount; ++i) {
                result.Points.emplace_back(pts[i * 3 + 0], pts[i * 3 + 1], pts[i * 3 + 2]);
                result.PointFlags.push_back(pFlags[i]);
            }
            result.PolyPath.assign(polyBuf.begin(), polyBuf.begin() + polyCount);
            return result;
        }

        result.Status = NavPathStatus::Failed;
        return result;
    }

    NavRaycastHit NavigationWorld::RaycastNavMesh(uint32_t agentTypeId,
                                                  const glm::vec3& start,
                                                  const glm::vec3& end,
                                                  const NavQueryFilter& filter,
                                                  const glm::vec3& halfExtents) const {
        std::shared_lock lock(m_Impl->WorldMutex);
        NavRaycastHit out;

        const auto candidates = m_Impl->CollectCandidateLayers(agentTypeId, start, true);
        if (candidates.empty()) {
            return out;
        }

        dtQueryFilter dtFilter;
        FillDtQueryFilter(filter, dtFilter);
        const float sPos[3] = {start.x, start.y, start.z};
        const float ePos[3] = {end.x, end.y, end.z};
        const float ext[3] = {halfExtents.x, halfExtents.y, halfExtents.z};

        for (const NavLayerRuntime* layer : candidates) {
            ScopedQueryGuard guard(layer);
            if (!guard.Query) {
                continue;
            }
            dtPolyRef startRef = 0;
            float startNearest[3]{};
            guard.Query->findNearestPoly(sPos, ext, &dtFilter, &startRef, startNearest);
            if (startRef == 0) {
                continue;
            }

            dtRaycastHit dtHit{};
            dtPolyRef visited[512]{};
            dtHit.path = visited;
            dtHit.maxPath = 512;
            const dtStatus st = guard.Query->raycast(startRef, startNearest, ePos, &dtFilter, 0u, &dtHit, 0);
            if (dtStatusFailed(st)) {
                continue;
            }

            if (dtHit.t >= 0.0f && dtHit.t <= 1.0f) {
                out.Hit = true;
                out.T = dtHit.t;
                const glm::vec3 sVec{startNearest[0], startNearest[1], startNearest[2]};
                out.HitPoint = sVec + (end - sVec) * dtHit.t;
                out.HitNormal = glm::vec3{dtHit.hitNormal[0], dtHit.hitNormal[1], dtHit.hitNormal[2]};
                out.HitPoly = (dtHit.pathCount > 0) ? visited[dtHit.pathCount - 1] : startRef;
            } else {
                out.Hit = false;
                out.T = 1.0f;
                out.HitPoint = end;
            }
            return out;
        }

        return out;
    }

    NavPointSample NavigationWorld::FindNearestPoint(uint32_t agentTypeId,
                                                     const glm::vec3& point,
                                                     const NavQueryFilter& filter,
                                                     const glm::vec3& halfExtents) const {
        std::shared_lock lock(m_Impl->WorldMutex);
        NavPointSample sample;

        const auto candidates = m_Impl->CollectCandidateLayers(agentTypeId, point, true);
        if (candidates.empty()) {
            return sample;
        }

        dtQueryFilter dtFilter;
        FillDtQueryFilter(filter, dtFilter);
        const float p[3] = {point.x, point.y, point.z};
        const float ext[3] = {halfExtents.x, halfExtents.y, halfExtents.z};

        for (const NavLayerRuntime* layer : candidates) {
            ScopedQueryGuard guard(layer);
            if (!guard.Query) {
                continue;
            }
            dtPolyRef ref = 0;
            float nearest[3]{};
            const dtStatus st = guard.Query->findNearestPoly(p, ext, &dtFilter, &ref, nearest);
            if (dtStatusSucceed(st) && ref != 0) {
                sample.Valid = true;
                sample.Position = glm::vec3{nearest[0], nearest[1], nearest[2]};
                sample.PolyRef = static_cast<NavPolyRef>(ref);

                const dtMeshTile* tile = nullptr;
                const dtPoly* poly = nullptr;
                if (const dtNavMesh* nav = NavMeshTileCacheInternal::GetDtNavMesh(layer->TileCache)) {
                    if (dtStatusSucceed(nav->getTileAndPolyByRef(ref, &tile, &poly)) && poly) {
                        sample.AreaId = static_cast<NavAreaId>(poly->getArea());
                    }
                }
                return sample;
            }
        }

        return sample;
    }

    NavPointSample NavigationWorld::FindRandomPoint(uint32_t agentTypeId,
                                                    const NavQueryFilter& filter,
                                                    uint32_t seed) const {
        std::shared_lock lock(m_Impl->WorldMutex);
        NavPointSample sample;

        const auto candidates = m_Impl->CollectCandidateLayers(agentTypeId, glm::vec3{0.0f}, false);
        if (candidates.empty()) {
            return sample;
        }

        if (seed != 0u) {
            t_NavRng.seed(seed);
        }

        dtQueryFilter dtFilter;
        FillDtQueryFilter(filter, dtFilter);

        for (const NavLayerRuntime* layer : candidates) {
            if (layer->TileCache.GetPolygonCount() == 0) {
                continue;
            }
            ScopedQueryGuard guard(layer);
            if (!guard.Query) {
                continue;
            }
            dtPolyRef ref = 0;
            float pt[3]{};
            const dtStatus st = guard.Query->findRandomPoint(&dtFilter, &ThreadLocalFrand, &ref, pt);
            if (dtStatusSucceed(st) && ref != 0) {
                sample.Valid = true;
                sample.Position = glm::vec3{pt[0], pt[1], pt[2]};
                sample.PolyRef = static_cast<NavPolyRef>(ref);
                if (const dtNavMesh* nav = NavMeshTileCacheInternal::GetDtNavMesh(layer->TileCache)) {
                    const dtMeshTile* tile = nullptr;
                    const dtPoly* poly = nullptr;
                    if (dtStatusSucceed(nav->getTileAndPolyByRef(ref, &tile, &poly)) && poly) {
                        sample.AreaId = static_cast<NavAreaId>(poly->getArea());
                    }
                }
                return sample;
            }
        }

        return sample;
    }

    NavPointSample NavigationWorld::FindRandomPointAroundCircle(uint32_t agentTypeId,
                                                                const glm::vec3& center,
                                                                float maxRadius,
                                                                const NavQueryFilter& filter,
                                                                uint32_t seed,
                                                                const glm::vec3& halfExtents) const {
        std::shared_lock lock(m_Impl->WorldMutex);
        NavPointSample sample;

        const auto candidates = m_Impl->CollectCandidateLayers(agentTypeId, center, true);
        if (candidates.empty()) {
            return sample;
        }

        if (seed != 0u) {
            t_NavRng.seed(seed);
        }

        dtQueryFilter dtFilter;
        FillDtQueryFilter(filter, dtFilter);
        const float cPos[3] = {center.x, center.y, center.z};
        const float ext[3] = {halfExtents.x, halfExtents.y, halfExtents.z};

        for (const NavLayerRuntime* layer : candidates) {
            ScopedQueryGuard guard(layer);
            if (!guard.Query) {
                continue;
            }
            dtPolyRef centerRef = 0;
            float nearestCenter[3]{};
            guard.Query->findNearestPoly(cPos, ext, &dtFilter, &centerRef, nearestCenter);
            if (centerRef == 0) {
                continue;
            }

            dtPolyRef randRef = 0;
            float randPt[3]{};
            const dtStatus st = guard.Query->findRandomPointAroundCircle(
                centerRef, nearestCenter, std::max(0.0f, maxRadius), &dtFilter, &ThreadLocalFrand, &randRef, randPt);
            if (dtStatusSucceed(st) && randRef != 0) {
                sample.Valid = true;
                sample.Position = glm::vec3{randPt[0], randPt[1], randPt[2]};
                sample.PolyRef = static_cast<NavPolyRef>(randRef);
                if (const dtNavMesh* nav = NavMeshTileCacheInternal::GetDtNavMesh(layer->TileCache)) {
                    const dtMeshTile* tile = nullptr;
                    const dtPoly* poly = nullptr;
                    if (dtStatusSucceed(nav->getTileAndPolyByRef(randRef, &tile, &poly)) && poly) {
                        sample.AreaId = static_cast<NavAreaId>(poly->getArea());
                    }
                }
                return sample;
            }
        }

        return sample;
    }

    NavCrowdAgentHandle NavigationWorld::AddAgent(uint32_t agentTypeId,
                                                  const glm::vec3& position,
                                                  const NavCrowdAgentParams& params) {
        std::unique_lock lock(m_Impl->WorldMutex);
        const auto candidates = m_Impl->CollectCandidateVolumesMutable(agentTypeId, position);
        for (MountedVolume* vol : candidates) {
            auto layerIt = vol->Layers.find(agentTypeId);
            if (layerIt == vol->Layers.end()) {
                continue;
            }
            NavLayerRuntime* layer = layerIt->second.get();
            if (!layer->EnsureCrowdInitialized() || !layer->Crowd) {
                continue;
            }

            dtCrowdAgentParams dtParams{};
            ToDtCrowdParams(params, dtParams);
            const float posArr[3] = {position.x, position.y, position.z};
            const int idx = layer->Crowd->addAgent(posArr, &dtParams);
            if (idx >= 0) {
                const NavCrowdAgentHandle handle = m_Impl->NextCrowdHandle++;
                m_Impl->CrowdHandles[handle] = CrowdSlotRef{vol->Desc.VolumeId, agentTypeId, idx};
                return handle;
            }
        }
        return kInvalidCrowdAgentHandle;
    }

    bool NavigationWorld::RemoveAgent(NavCrowdAgentHandle handle) {
        std::unique_lock lock(m_Impl->WorldMutex);
        const auto slotIt = m_Impl->CrowdHandles.find(handle);
        if (slotIt == m_Impl->CrowdHandles.end()) {
            return false;
        }
        const CrowdSlotRef slot = slotIt->second;
        m_Impl->CrowdHandles.erase(slotIt);

        auto volIt = m_Impl->Volumes.find(slot.VolumeId);
        if (volIt == m_Impl->Volumes.end()) {
            return false;
        }
        auto layerIt = volIt->second.Layers.find(slot.AgentTypeId);
        if (layerIt == volIt->second.Layers.end() || !layerIt->second->Crowd) {
            return false;
        }
        layerIt->second->Crowd->removeAgent(slot.CrowdIndex);
        return true;
    }

    bool NavigationWorld::RequestMoveTarget(NavCrowdAgentHandle handle,
                                            const glm::vec3& target,
                                            const NavQueryFilter* filter) {
        std::unique_lock lock(m_Impl->WorldMutex);
        const auto slotIt = m_Impl->CrowdHandles.find(handle);
        if (slotIt == m_Impl->CrowdHandles.end()) {
            return false;
        }
        const CrowdSlotRef slot = slotIt->second;
        auto volIt = m_Impl->Volumes.find(slot.VolumeId);
        if (volIt == m_Impl->Volumes.end()) {
            return false;
        }
        auto layerIt = volIt->second.Layers.find(slot.AgentTypeId);
        if (layerIt == volIt->second.Layers.end() || !layerIt->second->Crowd) {
            return false;
        }
        NavLayerRuntime* layer = layerIt->second.get();
        if (filter) {
            if (dtQueryFilter* crowdFilter = layer->Crowd->getEditableFilter(0)) {
                FillDtQueryFilter(*filter, *crowdFilter);
            }
        }

        ScopedQueryGuard guard(layer);
        if (!guard.Query) {
            return false;
        }

        dtQueryFilter qFilter;
        if (filter) {
            FillDtQueryFilter(*filter, qFilter);
        } else if (const dtQueryFilter* cf = layer->Crowd->getFilter(0)) {
            qFilter = *cf;
        }

        const float tgtPos[3] = {target.x, target.y, target.z};
        const float* ext = layer->Crowd->getQueryHalfExtents();
        const float fallbackExt[3] = {2.0f, 4.0f, 2.0f};
        dtPolyRef targetRef = 0;
        float nearest[3]{};
        guard.Query->findNearestPoly(tgtPos, ext ? ext : fallbackExt, &qFilter, &targetRef, nearest);
        if (targetRef == 0) {
            return false;
        }
        return layer->Crowd->requestMoveTarget(slot.CrowdIndex, targetRef, nearest);
    }

    bool NavigationWorld::ResetMoveTarget(NavCrowdAgentHandle handle) {
        std::unique_lock lock(m_Impl->WorldMutex);
        const auto slotIt = m_Impl->CrowdHandles.find(handle);
        if (slotIt == m_Impl->CrowdHandles.end()) {
            return false;
        }
        const CrowdSlotRef slot = slotIt->second;
        auto volIt = m_Impl->Volumes.find(slot.VolumeId);
        if (volIt == m_Impl->Volumes.end()) {
            return false;
        }
        auto layerIt = volIt->second.Layers.find(slot.AgentTypeId);
        if (layerIt == volIt->second.Layers.end() || !layerIt->second->Crowd) {
            return false;
        }
        return layerIt->second->Crowd->resetMoveTarget(slot.CrowdIndex);
    }

    bool NavigationWorld::UpdateAgentParams(NavCrowdAgentHandle handle, const NavCrowdAgentParams& params) {
        std::unique_lock lock(m_Impl->WorldMutex);
        const auto slotIt = m_Impl->CrowdHandles.find(handle);
        if (slotIt == m_Impl->CrowdHandles.end()) {
            return false;
        }
        const CrowdSlotRef slot = slotIt->second;
        auto volIt = m_Impl->Volumes.find(slot.VolumeId);
        if (volIt == m_Impl->Volumes.end()) {
            return false;
        }
        auto layerIt = volIt->second.Layers.find(slot.AgentTypeId);
        if (layerIt == volIt->second.Layers.end() || !layerIt->second->Crowd) {
            return false;
        }
        dtCrowdAgentParams dtParams{};
        ToDtCrowdParams(params, dtParams);
        layerIt->second->Crowd->updateAgentParameters(slot.CrowdIndex, &dtParams);
        return true;
    }

    bool NavigationWorld::SyncAgentPositionAndVelocity(NavCrowdAgentHandle handle,
                                                       const glm::vec3& position,
                                                       const glm::vec3& velocity,
                                                       float repathDeviationThreshold) {
        std::unique_lock lock(m_Impl->WorldMutex);
        const auto slotIt = m_Impl->CrowdHandles.find(handle);
        if (slotIt == m_Impl->CrowdHandles.end()) {
            return false;
        }
        const CrowdSlotRef slot = slotIt->second;
        auto volIt = m_Impl->Volumes.find(slot.VolumeId);
        if (volIt == m_Impl->Volumes.end()) {
            return false;
        }
        auto layerIt = volIt->second.Layers.find(slot.AgentTypeId);
        if (layerIt == volIt->second.Layers.end() || !layerIt->second->Crowd) {
            return false;
        }
        NavLayerRuntime* layer = layerIt->second.get();
        dtCrowdAgent* ag = layer->Crowd->getEditableAgent(slot.CrowdIndex);
        if (!ag || !ag->active) {
            return false;
        }

        const glm::vec3 crowdPos{ag->npos[0], ag->npos[1], ag->npos[2]};
        const float deviation = glm::distance(crowdPos, position);
        const float posArr[3] = {position.x, position.y, position.z};
        const float velArr[3] = {velocity.x, velocity.y, velocity.z};

        ScopedQueryGuard guard(layer);
        const dtQueryFilter* filter = layer->Crowd->getFilter(ag->params.queryFilterType);
        if (guard.Query && filter) {
            if (deviation > repathDeviationThreshold || !ag->corridor.isValid(4, guard.Query, filter)) {
                dtPolyRef nearestRef = 0;
                float nearestPos[3]{};
                const float ext[3] = {2.0f, 4.0f, 2.0f};
                guard.Query->findNearestPoly(posArr, ext, filter, &nearestRef, nearestPos);
                if (nearestRef != 0) {
                    ag->corridor.reset(nearestRef, nearestPos);
                    ag->npos[0] = nearestPos[0];
                    ag->npos[1] = nearestPos[1];
                    ag->npos[2] = nearestPos[2];
                    if (ag->targetState == DT_CROWDAGENT_TARGET_VALID || ag->targetState == DT_CROWDAGENT_TARGET_FAILED) {
                        layer->Crowd->requestMoveTarget(slot.CrowdIndex, ag->targetRef, ag->targetPos);
                    }
                }
            } else {
                ag->corridor.movePosition(posArr, guard.Query, filter);
                ag->npos[0] = posArr[0];
                ag->npos[1] = posArr[1];
                ag->npos[2] = posArr[2];
            }
        } else {
            ag->npos[0] = posArr[0];
            ag->npos[1] = posArr[1];
            ag->npos[2] = posArr[2];
        }

        ag->vel[0] = velArr[0];
        ag->vel[1] = velArr[1];
        ag->vel[2] = velArr[2];
        return true;
    }

    void NavigationWorld::TickCrowd(float dt) {
        KITE_PROFILE_SCOPE_CAT("NavigationWorld::TickCrowd", "Navigation");
        if (dt <= 0.0f) {
            return;
        }
        std::unique_lock lock(m_Impl->WorldMutex);
        for (auto& [_, vol] : m_Impl->Volumes) {
            for (auto& [__, layer] : vol.Layers) {
                if (layer->Crowd) {
                    layer->Crowd->update(dt, nullptr);
                }
            }
        }
    }

    bool NavigationWorld::GetAgentState(NavCrowdAgentHandle handle, NavCrowdAgentState& outState) const {
        std::shared_lock lock(m_Impl->WorldMutex);
        const auto slotIt = m_Impl->CrowdHandles.find(handle);
        if (slotIt == m_Impl->CrowdHandles.end()) {
            return false;
        }
        const CrowdSlotRef slot = slotIt->second;
        const auto volIt = m_Impl->Volumes.find(slot.VolumeId);
        if (volIt == m_Impl->Volumes.end()) {
            return false;
        }
        const auto layerIt = volIt->second.Layers.find(slot.AgentTypeId);
        if (layerIt == volIt->second.Layers.end() || !layerIt->second->Crowd) {
            return false;
        }
        const dtCrowdAgent* ag = layerIt->second->Crowd->getAgent(slot.CrowdIndex);
        if (!ag || !ag->active) {
            return false;
        }

        outState.Active = ag->active;
        outState.TargetState = ag->targetState;
        outState.HasTarget = (ag->targetState != DT_CROWDAGENT_TARGET_NONE &&
                              ag->targetState != DT_CROWDAGENT_TARGET_FAILED);
        outState.OnOffMeshLink = (ag->state == DT_CROWDAGENT_STATE_OFFMESH);
        outState.Position = glm::vec3{ag->npos[0], ag->npos[1], ag->npos[2]};
        outState.Velocity = glm::vec3{ag->vel[0], ag->vel[1], ag->vel[2]};
        outState.DesiredVelocity = glm::vec3{ag->dvel[0], ag->dvel[1], ag->dvel[2]};
        outState.TargetPosition = glm::vec3{ag->targetPos[0], ag->targetPos[1], ag->targetPos[2]};
        outState.DistanceToTarget = outState.HasTarget ? glm::distance(outState.Position, outState.TargetPosition) : 0.0f;
        return true;
    }

    void NavigationWorld::ExtractDebugLines(uint32_t drawMask,
                                            std::vector<NavDebugLine>& outLines,
                                            uint32_t agentTypeId) const {
        KITE_PROFILE_SCOPE_CAT("NavigationWorld::ExtractDebugLines", "Navigation");
        if (drawMask == NavDebugDraw_None) {
            return;
        }

        std::shared_lock lock(m_Impl->WorldMutex);
        for (const auto& [_, vol] : m_Impl->Volumes) {
            for (const auto& [aid, layer] : vol.Layers) {
                if (agentTypeId != 0xFFFFFFFFu && aid != agentTypeId) {
                    continue;
                }
                const dtNavMesh* nav = NavMeshTileCacheInternal::GetDtNavMesh(layer->TileCache);
                if (!nav) {
                    continue;
                }

                if ((drawMask & (NavDebugDraw_Polys | NavDebugDraw_TileBorders | NavDebugDraw_OffMeshLinks)) != 0u) {
                    for (int t = 0; t < nav->getMaxTiles(); ++t) {
                        const dtMeshTile* tile = nav->getTile(t);
                        if (!tile || !tile->header) {
                            continue;
                        }

                        if ((drawMask & NavDebugDraw_TileBorders) != 0u) {
                            const float* bmin = tile->header->bmin;
                            const float* bmax = tile->header->bmax;
                            const glm::vec3 p[8] = {
                                {bmin[0], bmin[1], bmin[2]}, {bmax[0], bmin[1], bmin[2]},
                                {bmax[0], bmin[1], bmax[2]}, {bmin[0], bmin[1], bmax[2]},
                                {bmin[0], bmax[1], bmin[2]}, {bmax[0], bmax[1], bmin[2]},
                                {bmax[0], bmax[1], bmax[2]}, {bmin[0], bmax[1], bmax[2]}
                            };
                            constexpr uint32_t kBorderCol = 0xFFCC9933u;
                            constexpr int edges[12][2] = {
                                {0,1},{1,2},{2,3},{3,0},{4,5},{5,6},{6,7},{7,4},{0,4},{1,5},{2,6},{3,7}
                            };
                            for (const auto& e : edges) {
                                outLines.push_back(NavDebugLine{p[e[0]], p[e[1]], kBorderCol});
                            }
                        }

                        for (int pIdx = 0; pIdx < tile->header->polyCount; ++pIdx) {
                            const dtPoly& poly = tile->polys[pIdx];
                            if (poly.getType() == DT_POLYTYPE_GROUND && (drawMask & NavDebugDraw_Polys) != 0u) {
                                const uint32_t col = ColorForArea(poly.getArea());
                                const int nv = poly.vertCount;
                                for (int k = 0; k < nv; ++k) {
                                    const unsigned short vi0 = poly.verts[k];
                                    const unsigned short vi1 = poly.verts[(k + 1) % nv];
                                    const float* v0 = &tile->verts[vi0 * 3];
                                    const float* v1 = &tile->verts[vi1 * 3];
                                    outLines.push_back(NavDebugLine{
                                        glm::vec3{v0[0], v0[1] + 0.03f, v0[2]},
                                        glm::vec3{v1[0], v1[1] + 0.03f, v1[2]},
                                        col});
                                }
                            } else if (poly.getType() == DT_POLYTYPE_OFFMESH_CONNECTION &&
                                       (drawMask & NavDebugDraw_OffMeshLinks) != 0u) {
                                const int conIdx = pIdx - tile->header->offMeshBase;
                                if (conIdx >= 0 && conIdx < tile->header->offMeshConCount && tile->offMeshCons) {
                                    const dtOffMeshConnection& con = tile->offMeshCons[conIdx];
                                    outLines.push_back(NavDebugLine{
                                        glm::vec3{con.pos[0], con.pos[1] + 0.05f, con.pos[2]},
                                        glm::vec3{con.pos[3], con.pos[4] + 0.05f, con.pos[5]},
                                        0xFFFFEE33u});
                                }
                            }
                        }
                    }
                }

                if ((drawMask & NavDebugDraw_Obstacles) != 0u) {
                    layer->TileCache.AppendObstacleDebugLines(outLines);
                }

                if ((drawMask & NavDebugDraw_AgentPaths) != 0u && layer->Crowd) {
                    for (int a = 0; a < layer->Crowd->getAgentCount(); ++a) {
                        const dtCrowdAgent* ag = layer->Crowd->getAgent(a);
                        if (!ag || !ag->active) {
                            continue;
                        }
                        glm::vec3 prev{ag->npos[0], ag->npos[1] + 0.1f, ag->npos[2]};
                        for (int c = 0; c < ag->ncorners; ++c) {
                            const glm::vec3 cur{
                                ag->cornerVerts[c * 3 + 0],
                                ag->cornerVerts[c * 3 + 1] + 0.1f,
                                ag->cornerVerts[c * 3 + 2]
                            };
                            outLines.push_back(NavDebugLine{prev, cur, 0xFF33FFFFu});
                            prev = cur;
                        }
                    }
                }
            }
        }
    }

} // namespace Kite::Navigation
