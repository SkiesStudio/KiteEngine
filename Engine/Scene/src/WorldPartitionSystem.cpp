#include <Kite/WorldPartitionSystem.hpp>
#include <Kite/DataComponents.hpp>
#include <Kite/JobSystem.hpp>
#include <Kite/MemoryTelemetry.hpp>
#include <Kite/Profiler.hpp>
#include <Kite/SceneData.hpp>

#include <algorithm>
#include <cmath>
#include <limits>
#include <utility>

namespace Kite {
namespace {

uint64_t EstimatePayloadRamBytes(const WorldPartitionCellPayload& p) noexcept {
    uint64_t bytes = sizeof(p) + p.SceneDeltaText.size();
    for (const auto& s : p.TerrainTilePaths) bytes += s.size() + 32ull;
    for (const auto& s : p.FoliageCellPaths) bytes += s.size() + 32ull;
    bytes += p.EmbeddedSplineUUIDs.size() * sizeof(uint64_t);
    return bytes;
}

double MinDistSqToAnchorsD(WorldTileCoord coord,
                           double cellSizeMeters,
                           std::span<const glm::dvec3> anchorsD) noexcept {
    if (anchorsD.empty()) return std::numeric_limits<double>::max();
    const double cx = (static_cast<double>(coord.X) + 0.5) * cellSizeMeters;
    const double cz = (static_cast<double>(coord.Z) + 0.5) * cellSizeMeters;
    double best = std::numeric_limits<double>::max();
    for (const auto& a : anchorsD) {
        const double dx = cx - a.x;
        const double dz = cz - a.z;
        const double dSq = dx * dx + dz * dz;
        if (dSq < best) best = dSq;
    }
    return best;
}

} // namespace

WorldPartitionSystem::WorldPartitionSystem()
    : m_SharedState(std::make_shared<SharedState>()) {}

WorldPartitionSystem::~WorldPartitionSystem() {
    Shutdown(nullptr, nullptr);
}

void WorldPartitionSystem::Configure(const WorldPartitionConfig& config) {
    m_Config = config;
    if (m_Config.CellSizeMeters < 16.0) m_Config.CellSizeMeters = 16.0;
    if (m_Config.StreamInRadiusMeters < m_Config.CellSizeMeters * 0.5) {
        m_Config.StreamInRadiusMeters = m_Config.CellSizeMeters * 0.5;
    }
    if (m_Config.StreamOutRadiusMeters <= m_Config.StreamInRadiusMeters) {
        m_Config.StreamOutRadiusMeters = m_Config.StreamInRadiusMeters + m_Config.CellSizeMeters * 0.5;
    }
    if (m_Config.MaxConcurrentLoads == 0u) m_Config.MaxConcurrentLoads = 1u;
    if (m_Config.MaxActivationsPerTick == 0u) m_Config.MaxActivationsPerTick = 1u;
}

void WorldPartitionSystem::SetCellPathResolver(CellPathResolverFn resolver) {
    m_PathResolver = std::move(resolver);
}

void WorldPartitionSystem::RegisterCell(WorldTileCoord coord, std::string virtualPath) {
    auto& slot = m_Cells[coord];
    slot.Coord = coord;
    slot.VirtualPath = std::move(virtualPath);
}

void WorldPartitionSystem::ClearRegisteredCells() {
    Shutdown(nullptr, nullptr);
    m_Cells.clear();
}

std::string WorldPartitionSystem::ResolveCellPath(WorldTileCoord coord) const {
    if (m_PathResolver) return m_PathResolver(coord);
    std::string dir = m_Config.CellDirectory.empty() ? std::string("world_cells") : m_Config.CellDirectory;
    while (!dir.empty() && (dir.back() == '/' || dir.back() == '\\')) dir.pop_back();
    return dir + "/cell_" + std::to_string(coord.X) + "_" + std::to_string(coord.Z) + ".kitecell";
}

void WorldPartitionSystem::Update(SceneData& scene, PhysicsScene* physicsScene) {
    if (!m_Config.Enabled) return;
    std::vector<glm::dvec3> anchorsD;
    const auto& registry = scene.GetRegistry();
    auto view = registry.view<const TransformComponent, const WorldStreamingSourceComponent>();
    for (auto entity : view) {
        const auto& src = view.get<const WorldStreamingSourceComponent>(entity);
        if (!src.Enabled) continue;
        const auto& tc = view.get<const TransformComponent>(entity);
        anchorsD.push_back(tc.GetWorldTranslationD());
    }
    if (anchorsD.empty()) {
        anchorsD.push_back(scene.GetWorldOriginFrame().OriginD);
    }
    UpdateWithAnchors(&scene, physicsScene, anchorsD);
}

void WorldPartitionSystem::UpdateWithAnchors(SceneData* scene,
                                               PhysicsScene*,
                                               std::span<const glm::dvec3> anchorsD) {
    KITE_PROFILE_SCOPE_CAT("WorldPartition::Update", "World");
    if (!m_Config.Enabled || !m_SharedState) return;
    ++m_Tick;

    // 1. Move completed worker payloads onto main-thread backlog
    {
        std::lock_guard<std::mutex> lock(m_SharedState->CompletedMutex);
        if (!m_SharedState->CompletedQueue.empty()) {
            for (auto& job : m_SharedState->CompletedQueue) {
                m_PendingActivations.push_back(std::move(job));
            }
            m_SharedState->CompletedQueue.clear();
        }
    }

    // 2. Activate bounded batch on owner thread
    uint32_t activated = 0u;
    std::vector<CompletedCellJob> leftover;
    for (auto& job : m_PendingActivations) {
        if (activated < m_Config.MaxActivationsPerTick) {
            ActivateCompletedJob(job, scene);
            ++activated;
        } else {
            leftover.push_back(std::move(job));
        }
    }
    m_PendingActivations = std::move(leftover);

    // 3. Touch resident cells in StreamOut radius & evict distant cells (hysteresis)
    const double outRSq = m_Config.StreamOutRadiusMeters * m_Config.StreamOutRadiusMeters;
    const double inRSq = m_Config.StreamInRadiusMeters * m_Config.StreamInRadiusMeters;
    for (auto& [coord, slot] : m_Cells) {
        if (slot.State != WorldCellResidencyState::Loaded) continue;
        const double dSq = MinDistSqToAnchorsD(coord, m_Config.CellSizeMeters, anchorsD);
        if (dSq <= outRSq) {
            slot.LastUsedTick = m_Tick;
        } else {
            EvictSlot(slot, scene);
        }
    }

    // 4. Discover & enqueue nearest-first async KTDC WPAR loads within StreamIn radius
    const uint32_t inFlight = m_SharedState->PendingJobs.load(std::memory_order_acquire) +
                              static_cast<uint32_t>(m_PendingActivations.size());
    if (inFlight < m_Config.MaxConcurrentLoads) {
        struct Candidate {
            WorldTileCoord Coord;
            double DistSq = 0.0;
        };
        std::vector<Candidate> candidates;
        for (const auto& [coord, slot] : m_Cells) {
            if (slot.State != WorldCellResidencyState::Unloaded) continue;
            const double dSq = MinDistSqToAnchorsD(coord, m_Config.CellSizeMeters, anchorsD);
            if (dSq <= inRSq) {
                candidates.push_back({ coord, dSq });
            }
        }
        std::sort(candidates.begin(), candidates.end(), [](const Candidate& a, const Candidate& b) {
            return a.DistSq < b.DistSq;
        });

        uint32_t budget = m_Config.MaxConcurrentLoads - inFlight;
        for (const auto& cand : candidates) {
            if (budget == 0u) break;
            auto it = m_Cells.find(cand.Coord);
            if (it == m_Cells.end()) continue;
            CellSlot& slot = it->second;
            const std::string path = slot.VirtualPath.empty() ? ResolveCellPath(cand.Coord) : slot.VirtualPath;
            slot.VirtualPath = path;
            slot.State = WorldCellResidencyState::Loading;

            std::shared_ptr<SharedState> shared = m_SharedState;
            const WorldTileCoord coord = cand.Coord;
            shared->PendingJobs.fetch_add(1u, std::memory_order_acq_rel);

            auto work = [shared, coord, path]() {
                CompletedCellJob completed{};
                completed.Coord = coord;
                if (shared->Alive.load(std::memory_order_acquire)) {
                    std::string err;
                    completed.Succeeded = WorldPartitionContainer::LoadCellFromVfs(path, completed.Payload, &err);
                    if (completed.Succeeded) {
                        completed.EstimatedRamBytes = EstimatePayloadRamBytes(completed.Payload);
                    }
                    std::lock_guard<std::mutex> lock(shared->CompletedMutex);
                    if (shared->Alive.load(std::memory_order_acquire)) {
                        shared->CompletedQueue.push_back(std::move(completed));
                    }
                }
                shared->PendingJobs.fetch_sub(1u, std::memory_order_acq_rel);
            };

            if (JobSystem::IsInitialized()) {
                JobHandle handle = JobSystem::Dispatch(std::move(work));
                handle.Detach();
            } else {
                work();
            }
            --budget;
        }
    }

    // 5. Enforce RAM budget via LRU eviction
    while (m_CurrentRamBytes > m_Config.RamBudgetBytes) {
        CellSlot* victim = nullptr;
        uint64_t oldestTick = std::numeric_limits<uint64_t>::max();
        double farthestSq = -1.0;
        for (auto& [coord, slot] : m_Cells) {
            if (slot.State != WorldCellResidencyState::Loaded) continue;
            const double dSq = MinDistSqToAnchorsD(coord, m_Config.CellSizeMeters, anchorsD);
            if (slot.LastUsedTick < oldestTick || (slot.LastUsedTick == oldestTick && dSq > farthestSq)) {
                oldestTick = slot.LastUsedTick;
                farthestSq = dSq;
                victim = &slot;
            }
        }
        if (!victim) break;
        EvictSlot(*victim, scene);
    }

    ReportMemoryTelemetry();
}

void WorldPartitionSystem::ActivateCompletedJob(const CompletedCellJob& job, SceneData* scene) {
    auto it = m_Cells.find(job.Coord);
    if (it == m_Cells.end()) return;
    CellSlot& slot = it->second;
    if (!job.Succeeded) {
        slot.State = WorldCellResidencyState::Unloaded;
        return;
    }

    if (slot.HasPayload) {
        EvictSlot(slot, scene);
    }
    slot.Payload = job.Payload;
    slot.HasPayload = true;
    slot.State = WorldCellResidencyState::Loaded;
    slot.LastUsedTick = m_Tick;
    slot.EstimatedRamBytes = job.EstimatedRamBytes;
    m_CurrentRamBytes += slot.EstimatedRamBytes;
    ++m_CompletedLoads;
}

void WorldPartitionSystem::EvictSlot(CellSlot& slot, SceneData* scene) {
    if (scene) {
        for (const UUID uid : slot.SpawnedEntityUUIDs) {
            if (Entity ent = scene->GetEntityByUUID(uid)) {
                scene->DestroyEntity(ent);
            }
        }
    }
    slot.SpawnedEntityUUIDs.clear();
    if (m_CurrentRamBytes >= slot.EstimatedRamBytes) {
        m_CurrentRamBytes -= slot.EstimatedRamBytes;
    } else {
        m_CurrentRamBytes = 0ull;
    }
    slot.EstimatedRamBytes = 0ull;
    slot.Payload = {};
    slot.HasPayload = false;
    slot.State = WorldCellResidencyState::Unloaded;
    ++m_EvictedCells;
}

void WorldPartitionSystem::ReportMemoryTelemetry() {
    auto& mem = MemoryTelemetryRegistry::Get();
    if (m_MemoryDomainId == UINT32_MAX) {
        m_MemoryDomainId = mem.RegisterCustomDomain("WorldPartitionCells", MemoryDomainKind::LogicalBreakdown);
    }
    mem.SetGauge(m_MemoryDomainId, m_CurrentRamBytes);
}

void WorldPartitionSystem::Shutdown(SceneData* scene, PhysicsScene*) {
    if (m_SharedState) {
        m_SharedState->Alive.store(false, std::memory_order_release);
        std::lock_guard<std::mutex> lock(m_SharedState->CompletedMutex);
        m_SharedState->CompletedQueue.clear();
    }
    m_PendingActivations.clear();
    for (auto& [coord, slot] : m_Cells) {
        if (slot.State == WorldCellResidencyState::Loaded || slot.HasPayload) {
            EvictSlot(slot, scene);
        } else {
            slot.State = WorldCellResidencyState::Unloaded;
        }
    }
    m_CurrentRamBytes = 0ull;
    if (m_MemoryDomainId != UINT32_MAX) {
        MemoryTelemetryRegistry::Get().SetGauge(m_MemoryDomainId, 0ull);
    }
    m_SharedState = std::make_shared<SharedState>();
}

bool WorldPartitionSystem::IsCellResident(WorldTileCoord coord) const {
    const auto it = m_Cells.find(coord);
    return it != m_Cells.end() && it->second.State == WorldCellResidencyState::Loaded;
}

const WorldPartitionCellPayload* WorldPartitionSystem::GetCellPayload(WorldTileCoord coord) const {
    const auto it = m_Cells.find(coord);
    if (it == m_Cells.end() || !it->second.HasPayload) return nullptr;
    return &it->second.Payload;
}

WorldPartitionStats WorldPartitionSystem::GetStats() const {
    WorldPartitionStats stats{};
    stats.RegisteredCellCount = static_cast<uint32_t>(m_Cells.size());
    for (const auto& [coord, slot] : m_Cells) {
        (void)coord;
        if (slot.State == WorldCellResidencyState::Loaded) ++stats.ResidentCellCount;
        else if (slot.State == WorldCellResidencyState::Loading) ++stats.LoadingCellCount;
    }
    stats.CompletedLoads = m_CompletedLoads;
    stats.EvictedCells = m_EvictedCells;
    stats.CurrentRamBytes = m_CurrentRamBytes;
    return stats;
}

} // namespace Kite
