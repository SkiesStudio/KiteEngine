#include <Kite/Navigation/NavMeshTileCache.hpp>
#include "NavInternal.hpp"

#include <DetourAlloc.h>

#include <algorithm>
#include <cstring>
#include <map>
#include <set>
#include <unordered_map>

namespace Kite::Navigation {

    namespace {

        class KiteTileCacheMeshProcess final : public dtTileCacheMeshProcess {
        public:
            uint32_t AgentTypeId = 0;
            float Origin[3]{};
            float TileWidth = 0.0f;
            float TileHeight = 0.0f;
            std::vector<NavOffMeshLinkInput> OffMeshLinks;
            TileOffMeshScratch Scratch;
            uint32_t ProcessCallCount = 0;

            void process(dtNavMeshCreateParams* params,
                         unsigned char* polyAreas,
                         unsigned short* polyFlags) override {
                if (!params) {
                    return;
                }
                ++ProcessCallCount;
                for (int i = 0; i < params->polyCount; ++i) {
                    const uint8_t rawArea = polyAreas[i];
                    polyFlags[i] = DefaultPolyFlagsForArea(static_cast<NavAreaId>(rawArea));
                }

                if (!OffMeshLinks.empty() && TileWidth > 0.0f && TileHeight > 0.0f) {
                    Scratch.PopulateForCreateParams(
                        AgentTypeId,
                        Origin,
                        TileWidth,
                        TileHeight,
                        OffMeshLinks,
                        *params);
                }
            }
        };

        [[nodiscard]] uint32_t ColorForObstacle() noexcept {
            return 0xFF2055FFu; // Orange-red ABGR
        }

        void AppendWireBox(std::vector<NavDebugLine>& out,
                           const glm::vec3& center,
                           const glm::vec3& halfExtents,
                           float yawRadians,
                           uint32_t color) {
            const float c = std::cos(yawRadians);
            const float s = std::sin(yawRadians);
            auto corner = [&](float sx, float sy, float sz) -> glm::vec3 {
                const float lx = sx * halfExtents.x;
                const float lz = sz * halfExtents.z;
                return glm::vec3{
                    center.x + (lx * c - lz * s),
                    center.y + sy * halfExtents.y,
                    center.z + (lx * s + lz * c)
                };
            };
            const glm::vec3 p[8] = {
                corner(-1.f, -1.f, -1.f), corner(+1.f, -1.f, -1.f),
                corner(+1.f, -1.f, +1.f), corner(-1.f, -1.f, +1.f),
                corner(-1.f, +1.f, -1.f), corner(+1.f, +1.f, -1.f),
                corner(+1.f, +1.f, +1.f), corner(-1.f, +1.f, +1.f)
            };
            constexpr int edges[12][2] = {
                {0,1},{1,2},{2,3},{3,0},
                {4,5},{5,6},{6,7},{7,4},
                {0,4},{1,5},{2,6},{3,7}
            };
            for (const auto& e : edges) {
                out.push_back(NavDebugLine{p[e[0]], p[e[1]], color});
            }
        }

        void AppendWireCylinder(std::vector<NavDebugLine>& out,
                                const glm::vec3& basePos,
                                float radius,
                                float height,
                                uint32_t color) {
            constexpr int kSegs = 12;
            constexpr float kTwoPi = 6.28318530718f;
            for (int i = 0; i < kSegs; ++i) {
                const float a0 = (static_cast<float>(i) / kSegs) * kTwoPi;
                const float a1 = (static_cast<float>((i + 1) % kSegs) / kSegs) * kTwoPi;
                const glm::vec3 b0{basePos.x + std::cos(a0) * radius, basePos.y, basePos.z + std::sin(a0) * radius};
                const glm::vec3 b1{basePos.x + std::cos(a1) * radius, basePos.y, basePos.z + std::sin(a1) * radius};
                const glm::vec3 t0{b0.x, basePos.y + height, b0.z};
                const glm::vec3 t1{b1.x, basePos.y + height, b1.z};
                out.push_back(NavDebugLine{b0, b1, color});
                out.push_back(NavDebugLine{t0, t1, color});
                if ((i % 3) == 0) {
                    out.push_back(NavDebugLine{b0, t0, color});
                }
            }
        }

    } // namespace

    struct NavMeshTileCache::Impl {
        dtNavMesh* NavMesh = nullptr;
        dtTileCache* TileCache = nullptr;
        dtTileCacheAlloc Alloc;
        KiteTileCacheCompressor Compressor;
        KiteTileCacheMeshProcess MeshProcess;

        NavMeshLayerData LayerConfig;
        bool Initialized = false;

        // Host-side obstacle table ensures arbitrary bursts never overflow dtTileCache::MAX_REQUESTS (64).
        std::unordered_map<uint64_t, NavObstacleDesc> DesiredObstacles;
        std::unordered_map<uint64_t, dtObstacleRef> ActiveObstacleRefs;
        std::set<uint64_t> PendingObstacleIds;
        bool TileCacheUpdateIdle = true;
        bool HasQueuedRequestsInDt = false;

        ~Impl() {
            Reset();
        }

        void Reset() {
            DesiredObstacles.clear();
            ActiveObstacleRefs.clear();
            PendingObstacleIds.clear();
            TileCacheUpdateIdle = true;
            HasQueuedRequestsInDt = false;

            if (TileCache) {
                dtFreeTileCache(TileCache);
                TileCache = nullptr;
            }
            if (NavMesh) {
                dtFreeNavMesh(NavMesh);
                NavMesh = nullptr;
            }
            Initialized = false;
        }
    };

    dtNavMesh* NavMeshTileCacheInternal::GetDtNavMesh(const NavMeshTileCache& cache) noexcept {
        return cache.m_Impl ? cache.m_Impl->NavMesh : nullptr;
    }

    NavMeshTileCache::NavMeshTileCache()
        : m_Impl(std::make_unique<Impl>()) {}

    NavMeshTileCache::~NavMeshTileCache() = default;
    NavMeshTileCache::NavMeshTileCache(NavMeshTileCache&&) noexcept = default;
    NavMeshTileCache& NavMeshTileCache::operator=(NavMeshTileCache&&) noexcept = default;

    bool NavMeshTileCache::InitializeFromLayer(const NavMeshLayerData& layerData,
                                               std::span<const NavOffMeshLinkInput> offMeshLinks,
                                               std::string* outError) {
        m_Impl->Reset();

        auto fail = [&](const char* msg) {
            m_Impl->Reset();
            if (outError) {
                *outError = msg;
            }
            return false;
        };

        if (!(layerData.TileWidth > 0.0f) || !(layerData.TileHeight > 0.0f) ||
            !(layerData.CellSize > 0.0f) || !(layerData.CellHeight > 0.0f)) {
            return fail("NavMeshLayerData has non-positive tile or cell dimensions");
        }

        const uint32_t minTileSlots = static_cast<uint32_t>(layerData.Tiles.size()) + 16u;
        const uint32_t maxTiles = std::clamp(std::max(layerData.MaxTiles, minTileSlots), 16u, 1048576u);
        const uint32_t maxPolys = std::max(layerData.MaxPolysPerTile, 16u);
        const uint32_t maxObstacles = std::clamp(layerData.MaxObstacles, 16u, 16384u);

        m_Impl->NavMesh = dtAllocNavMesh();
        if (!m_Impl->NavMesh) {
            return fail("Failed to allocate dtNavMesh");
        }

        dtNavMeshParams navParams{};
        std::memcpy(navParams.orig, layerData.Origin, sizeof(navParams.orig));
        navParams.tileWidth = layerData.TileWidth;
        navParams.tileHeight = layerData.TileHeight;
        navParams.maxTiles = static_cast<int>(maxTiles);
        navParams.maxPolys = static_cast<int>(maxPolys);

        if (dtStatusFailed(m_Impl->NavMesh->init(&navParams))) {
            return fail("dtNavMesh::init failed");
        }

        m_Impl->LayerConfig = layerData;
        m_Impl->LayerConfig.Tiles.clear();

        if (layerData.IsTileCache) {
            if (layerData.GridWidth <= 0 || layerData.GridHeight <= 0) {
                return fail("NavMeshLayerData tile grid dimensions must be > 0 for TileCache");
            }

            m_Impl->MeshProcess.AgentTypeId = layerData.AgentTypeId;
            std::memcpy(m_Impl->MeshProcess.Origin, layerData.Origin, sizeof(m_Impl->MeshProcess.Origin));
            m_Impl->MeshProcess.TileWidth = layerData.TileWidth;
            m_Impl->MeshProcess.TileHeight = layerData.TileHeight;
            m_Impl->MeshProcess.OffMeshLinks.assign(offMeshLinks.begin(), offMeshLinks.end());
            m_Impl->MeshProcess.ProcessCallCount = 0;

            m_Impl->TileCache = dtAllocTileCache();
            if (!m_Impl->TileCache) {
                return fail("Failed to allocate dtTileCache");
            }

            dtTileCacheParams tcParams{};
            std::memcpy(tcParams.orig, layerData.Origin, sizeof(tcParams.orig));
            tcParams.cs = layerData.CellSize;
            tcParams.ch = layerData.CellHeight;
            tcParams.width = layerData.GridWidth;
            tcParams.height = layerData.GridHeight;
            tcParams.walkableHeight = layerData.WalkableHeight;
            tcParams.walkableRadius = layerData.WalkableRadius;
            tcParams.walkableClimb = layerData.WalkableClimb;
            tcParams.maxSimplificationError = layerData.MaxSimplificationError;
            tcParams.maxTiles = static_cast<int>(maxTiles);
            tcParams.maxObstacles = static_cast<int>(maxObstacles);

            if (dtStatusFailed(m_Impl->TileCache->init(
                    &tcParams,
                    &m_Impl->Alloc,
                    &m_Impl->Compressor,
                    &m_Impl->MeshProcess))) {
                return fail("dtTileCache::init failed");
            }

            for (const auto& tile : layerData.Tiles) {
                if (tile.Data.empty()) {
                    continue;
                }
                unsigned char* mem = static_cast<unsigned char*>(
                    dtAlloc(tile.Data.size(), DT_ALLOC_PERM));
                if (!mem) {
                    return fail("Out of memory allocating compressed TileCache tile");
                }
                std::memcpy(mem, tile.Data.data(), tile.Data.size());

                dtCompressedTileRef tileRef = 0;
                const dtStatus addStatus = m_Impl->TileCache->addTile(
                    mem,
                    static_cast<int>(tile.Data.size()),
                    DT_COMPRESSEDTILE_FREE_DATA,
                    &tileRef);
                if (dtStatusFailed(addStatus)) {
                    dtFree(mem);
                    return fail("dtTileCache::addTile failed");
                }

                const dtStatus buildStatus = m_Impl->TileCache->buildNavMeshTile(tileRef, m_Impl->NavMesh);
                if (dtStatusFailed(buildStatus)) {
                    return fail("dtTileCache::buildNavMeshTile failed");
                }
            }
        } else {
            for (const auto& tile : layerData.Tiles) {
                if (tile.Data.empty()) {
                    continue;
                }
                unsigned char* mem = static_cast<unsigned char*>(
                    dtAlloc(tile.Data.size(), DT_ALLOC_PERM));
                if (!mem) {
                    return fail("Out of memory allocating static dtNavMesh tile");
                }
                std::memcpy(mem, tile.Data.data(), tile.Data.size());

                const dtStatus addStatus = m_Impl->NavMesh->addTile(
                    mem,
                    static_cast<int>(tile.Data.size()),
                    DT_TILE_FREE_DATA,
                    0,
                    nullptr);
                if (dtStatusFailed(addStatus)) {
                    dtFree(mem);
                    return fail("dtNavMesh::addTile failed");
                }
            }
        }

        m_Impl->Initialized = true;
        return true;
    }

    bool NavMeshTileCache::ReplaceTiles(std::span<const NavBakeTileData> tiles, std::string* outError) {
        if (!m_Impl->Initialized || !m_Impl->NavMesh) {
            if (outError) {
                *outError = "NavMeshTileCache is not initialized";
            }
            return false;
        }

        for (const auto& tile : tiles) {
            if (tile.Data.empty()) {
                continue;
            }
            if (m_Impl->TileCache) {
                if (dtCompressedTile* existing = m_Impl->TileCache->getTileAt(tile.Tx, tile.Ty, tile.TLayer)) {
                    const dtCompressedTileRef oldRef = m_Impl->TileCache->getTileRef(existing);
                    unsigned char* oldData = nullptr;
                    int oldSize = 0;
                    m_Impl->TileCache->removeTile(oldRef, &oldData, &oldSize);
                    if (oldData && (existing->flags & DT_COMPRESSEDTILE_FREE_DATA) == 0) {
                        dtFree(oldData);
                    }
                    // Note: dtTileCache::removeTile does not dtFree even if FREE_DATA when oldData!=0; free safely.
                    if (oldData && (existing->flags & DT_COMPRESSEDTILE_FREE_DATA) != 0) {
                        dtFree(oldData);
                    }
                }
                const dtTileRef navRef = m_Impl->NavMesh->getTileRefAt(tile.Tx, tile.Ty, tile.TLayer);
                if (navRef != 0) {
                    m_Impl->NavMesh->removeTile(navRef, nullptr, nullptr);
                }

                unsigned char* mem = static_cast<unsigned char*>(dtAlloc(tile.Data.size(), DT_ALLOC_PERM));
                if (!mem) {
                    if (outError) {
                        *outError = "Out of memory replacing TileCache tile";
                    }
                    return false;
                }
                std::memcpy(mem, tile.Data.data(), tile.Data.size());
                dtCompressedTileRef newRef = 0;
                if (dtStatusFailed(m_Impl->TileCache->addTile(
                        mem,
                        static_cast<int>(tile.Data.size()),
                        DT_COMPRESSEDTILE_FREE_DATA,
                        &newRef))) {
                    dtFree(mem);
                    if (outError) {
                        *outError = "dtTileCache::addTile failed during ReplaceTiles";
                    }
                    return false;
                }
                if (dtStatusFailed(m_Impl->TileCache->buildNavMeshTile(newRef, m_Impl->NavMesh))) {
                    if (outError) {
                        *outError = "dtTileCache::buildNavMeshTile failed during ReplaceTiles";
                    }
                    return false;
                }
            } else {
                const dtTileRef navRef = m_Impl->NavMesh->getTileRefAt(tile.Tx, tile.Ty, tile.TLayer);
                if (navRef != 0) {
                    m_Impl->NavMesh->removeTile(navRef, nullptr, nullptr);
                }
                unsigned char* mem = static_cast<unsigned char*>(dtAlloc(tile.Data.size(), DT_ALLOC_PERM));
                if (!mem) {
                    if (outError) {
                        *outError = "Out of memory replacing static NavMesh tile";
                    }
                    return false;
                }
                std::memcpy(mem, tile.Data.data(), tile.Data.size());
                if (dtStatusFailed(m_Impl->NavMesh->addTile(
                        mem,
                        static_cast<int>(tile.Data.size()),
                        DT_TILE_FREE_DATA,
                        0,
                        nullptr))) {
                    dtFree(mem);
                    if (outError) {
                        *outError = "dtNavMesh::addTile failed during ReplaceTiles";
                    }
                    return false;
                }
            }
        }

        // Re-apply active obstacles so they carve updated tiles cleanly.
        for (const auto& [id, _] : m_Impl->DesiredObstacles) {
            m_Impl->PendingObstacleIds.insert(id);
        }
        return true;
    }

    void NavMeshTileCache::Clear() {
        m_Impl->Reset();
    }

    bool NavMeshTileCache::IsInitialized() const noexcept {
        return m_Impl->Initialized;
    }

    bool NavMeshTileCache::IsDynamicTileCache() const noexcept {
        return m_Impl->Initialized && m_Impl->TileCache != nullptr;
    }

    uint32_t NavMeshTileCache::GetAgentTypeId() const noexcept {
        return m_Impl->LayerConfig.AgentTypeId;
    }

    uint32_t NavMeshTileCache::GetLoadedTileCount() const noexcept {
        if (!m_Impl->Initialized || !m_Impl->NavMesh) {
            return 0;
        }
        const dtNavMesh* nav = m_Impl->NavMesh;
        uint32_t count = 0;
        for (int i = 0; i < nav->getMaxTiles(); ++i) {
            const dtMeshTile* tile = nav->getTile(i);
            if (tile && tile->header) {
                ++count;
            }
        }
        return count;
    }

    uint32_t NavMeshTileCache::GetPolygonCount() const noexcept {
        if (!m_Impl->Initialized || !m_Impl->NavMesh) {
            return 0;
        }
        const dtNavMesh* nav = m_Impl->NavMesh;
        uint32_t total = 0;
        for (int i = 0; i < nav->getMaxTiles(); ++i) {
            const dtMeshTile* tile = nav->getTile(i);
            if (tile && tile->header) {
                total += static_cast<uint32_t>(tile->header->polyCount);
            }
        }
        return total;
    }

    uint64_t NavMeshTileCache::GetResidentMemoryBytes() const noexcept {
        if (!m_Impl->Initialized) {
            return 0;
        }
        uint64_t bytes = 0;
        if (m_Impl->NavMesh) {
            const dtNavMesh* nav = m_Impl->NavMesh;
            for (int i = 0; i < nav->getMaxTiles(); ++i) {
                const dtMeshTile* tile = nav->getTile(i);
                if (tile && tile->header && tile->dataSize > 0) {
                    bytes += static_cast<uint64_t>(tile->dataSize);
                }
            }
        }
        if (m_Impl->TileCache) {
            const dtTileCache* tc = m_Impl->TileCache;
            for (int i = 0; i < tc->getTileCount(); ++i) {
                const dtCompressedTile* ctile = tc->getTile(i);
                if (ctile && ctile->header && ctile->dataSize > 0) {
                    bytes += static_cast<uint64_t>(ctile->dataSize);
                }
            }
        }
        return bytes;
    }

    void NavMeshTileCache::AddOrUpdateObstacle(uint64_t obstacleId, const NavObstacleDesc& desc) {
        if (!m_Impl->Initialized || !m_Impl->TileCache) {
            return;
        }
        m_Impl->DesiredObstacles[obstacleId] = desc;
        m_Impl->PendingObstacleIds.insert(obstacleId);
    }

    void NavMeshTileCache::RemoveObstacle(uint64_t obstacleId) {
        if (!m_Impl->Initialized || !m_Impl->TileCache) {
            return;
        }
        m_Impl->DesiredObstacles.erase(obstacleId);
        m_Impl->PendingObstacleIds.insert(obstacleId);
    }

    NavTileUpdateStats NavMeshTileCache::TickUpdates(float dt, uint32_t maxTileRebuildsPerTick) {
        NavTileUpdateStats stats;
        if (!m_Impl->Initialized || !m_Impl->TileCache || !m_Impl->NavMesh) {
            return stats;
        }

        if (maxTileRebuildsPerTick == 0) {
            stats.PendingRebuilds = static_cast<uint32_t>(m_Impl->PendingObstacleIds.size()) +
                                    (m_Impl->TileCacheUpdateIdle ? 0u : 1u);
            stats.UpToDate = m_Impl->TileCacheUpdateIdle && m_Impl->PendingObstacleIds.empty() && !m_Impl->HasQueuedRequestsInDt;
            return stats;
        }

        auto submitPendingBatch = [&]() {
            constexpr uint32_t kMaxDtRequestsPerBatch = 32u;
            uint32_t submittedReqs = 0;
            auto it = m_Impl->PendingObstacleIds.begin();
            while (it != m_Impl->PendingObstacleIds.end() && submittedReqs < kMaxDtRequestsPerBatch) {
                const uint64_t id = *it;
                const auto desiredIt = m_Impl->DesiredObstacles.find(id);
                const auto activeIt = m_Impl->ActiveObstacleRefs.find(id);
                const uint32_t neededReqs =
                    (activeIt != m_Impl->ActiveObstacleRefs.end() ? 1u : 0u) +
                    (desiredIt != m_Impl->DesiredObstacles.end() ? 1u : 0u);
                if (neededReqs > 0u && submittedReqs + neededReqs > kMaxDtRequestsPerBatch) {
                    break;
                }

                bool ok = true;
                if (activeIt != m_Impl->ActiveObstacleRefs.end()) {
                    const dtStatus rmSt = m_Impl->TileCache->removeObstacle(activeIt->second);
                    if (dtStatusFailed(rmSt)) {
                        ok = false;
                    } else {
                        m_Impl->ActiveObstacleRefs.erase(activeIt);
                        ++submittedReqs;
                        m_Impl->HasQueuedRequestsInDt = true;
                    }
                }

                if (ok && desiredIt != m_Impl->DesiredObstacles.end()) {
                    const NavObstacleDesc& d = desiredIt->second;
                    dtObstacleRef newRef = 0;
                    dtStatus addSt = DT_SUCCESS;
                    if (d.Shape == NavObstacleShape::Cylinder) {
                        const float pos[3] = {d.Position.x, d.Position.y, d.Position.z};
                        addSt = m_Impl->TileCache->addObstacle(
                            pos,
                            std::max(0.05f, d.Radius),
                            std::max(0.05f, d.Height),
                            &newRef);
                    } else {
                        const float center[3] = {d.Position.x, d.Position.y, d.Position.z};
                        const float halfExtents[3] = {
                            std::max(0.05f, d.HalfExtents.x),
                            std::max(0.05f, d.HalfExtents.y),
                            std::max(0.05f, d.HalfExtents.z)
                        };
                        addSt = m_Impl->TileCache->addBoxObstacle(center, halfExtents, d.YawRadians, &newRef);
                    }
                    if (dtStatusFailed(addSt)) {
                        ok = false;
                    } else {
                        m_Impl->ActiveObstacleRefs[id] = newRef;
                        ++submittedReqs;
                        m_Impl->HasQueuedRequestsInDt = true;
                    }
                }

                if (!ok) {
                    break;
                }
                it = m_Impl->PendingObstacleIds.erase(it);
            }
        };

        const uint32_t maxLoopIters = std::max<uint32_t>(64u, maxTileRebuildsPerTick * 4u);
        uint32_t iter = 0;
        while (stats.RebuiltTiles < maxTileRebuildsPerTick && iter < maxLoopIters) {
            ++iter;
            if (m_Impl->TileCacheUpdateIdle && !m_Impl->HasQueuedRequestsInDt) {
                if (m_Impl->PendingObstacleIds.empty()) {
                    break;
                }
                submitPendingBatch();
                if (!m_Impl->HasQueuedRequestsInDt && !m_Impl->PendingObstacleIds.empty()) {
                    break;
                }
            }

            const bool hadWork = !m_Impl->TileCacheUpdateIdle || m_Impl->HasQueuedRequestsInDt;
            const uint32_t callsBefore = m_Impl->MeshProcess.ProcessCallCount;
            bool dtUpToDate = true;
            m_Impl->TileCache->update(dt, m_Impl->NavMesh, &dtUpToDate);
            m_Impl->HasQueuedRequestsInDt = false;
            m_Impl->TileCacheUpdateIdle = dtUpToDate;

            const bool builtTile = (m_Impl->MeshProcess.ProcessCallCount != callsBefore) || (hadWork && !dtUpToDate);
            if (builtTile) {
                ++stats.RebuiltTiles;
            }
        }

        stats.PendingRebuilds = static_cast<uint32_t>(m_Impl->PendingObstacleIds.size()) +
                                (m_Impl->TileCacheUpdateIdle ? 0u : 1u) +
                                (m_Impl->HasQueuedRequestsInDt ? 1u : 0u);
        stats.UpToDate = m_Impl->TileCacheUpdateIdle &&
                         m_Impl->PendingObstacleIds.empty() &&
                         !m_Impl->HasQueuedRequestsInDt;
        return stats;
    }

    uint32_t NavMeshTileCache::GetActiveObstacleCount() const noexcept {
        return static_cast<uint32_t>(m_Impl->DesiredObstacles.size());
    }

    void NavMeshTileCache::AppendObstacleDebugLines(std::vector<NavDebugLine>& outLines) const {
        if (!m_Impl->Initialized) {
            return;
        }
        const uint32_t color = ColorForObstacle();
        for (const auto& [_, d] : m_Impl->DesiredObstacles) {
            if (d.Shape == NavObstacleShape::Cylinder) {
                AppendWireCylinder(outLines, d.Position, d.Radius, d.Height, color);
            } else {
                AppendWireBox(outLines, d.Position, d.HalfExtents, d.YawRadians, color);
            }
        }
    }

} // namespace Kite::Navigation
