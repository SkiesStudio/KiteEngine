#include <KiteFoliage/FoliageCellManager.hpp>
#include <algorithm>
#include <cmath>

namespace KiteFoliage {
namespace {

struct AsyncCellBuildTask {
    NativeFoliageVolume* Volume = nullptr;
    std::shared_ptr<std::atomic<bool>> VolumeAlive;
    ScatterCellEnvironmentGrid Grid;
    std::vector<FoliageSpeciesRuntimeDesc> Palette;
    std::uint32_t SeedOffset = 0u;
    std::atomic<std::uint32_t>* CompletedCounter = nullptr;
    FoliageSpatialCell BuiltCell{};
    bool Succeeded = false;
};

void AsyncCellWork(void* raw) noexcept {
    auto* task = static_cast<AsyncCellBuildTask*>(raw);
    if (!task) return;
    task->Succeeded = FoliageScatterEngine::ScatterCellFromGrid(
        task->Grid, task->Palette, task->SeedOffset, task->BuiltCell);
}

void AsyncCellComplete(void* raw) noexcept {
    auto* task = static_cast<AsyncCellBuildTask*>(raw);
    if (!task) return;
    if (task->Volume && task->VolumeAlive && task->VolumeAlive->load(std::memory_order_acquire) && task->Succeeded) {
        FoliageCellManager::MergeBuiltCell(*task->Volume, std::move(task->BuiltCell));
    }
    if (task->CompletedCounter) {
        task->CompletedCounter->fetch_add(1u, std::memory_order_release);
    }
}

void AsyncCellDestroy(void* raw) noexcept {
    delete static_cast<AsyncCellBuildTask*>(raw);
}

void DestroyCellBatches(const Kite::SDK::ProceduralGeometryService* procGeo,
                        std::uint64_t owner,
                        std::uint64_t sceneId,
                        FoliageSpatialCell& cell) {
    if (procGeo && procGeo->DestroyInstancedBatch && owner != 0ull && sceneId != 0ull) {
        for (auto& sp : cell.Species) {
            if (sp.BatchId != 0ull) {
                procGeo->DestroyInstancedBatch(procGeo->User, owner, sceneId, sp.BatchId);
                sp.BatchId = 0ull;
            }
        }
    }
    cell.BatchId = 0ull;
}

} // namespace

FoliageSpatialCell* FoliageCellManager::FindCell(NativeFoliageVolume& volume, std::int32_t cellX, std::int32_t cellZ) {
    for (auto& c : volume.Cells) {
        if (c.CellX == cellX && c.CellZ == cellZ) return &c;
    }
    return nullptr;
}

void FoliageCellManager::MergeBuiltCell(NativeFoliageVolume& volume, FoliageSpatialCell built) {
    if (FoliageSpatialCell* existing = FindCell(volume, built.CellX, built.CellZ)) {
        for (auto& newSp : built.Species) {
            for (const auto& oldSp : existing->Species) {
                if (oldSp.SpeciesId == newSp.SpeciesId) {
                    newSp.BatchId = oldSp.BatchId;
                    break;
                }
            }
        }
        *existing = std::move(built);
    } else {
        volume.Cells.push_back(std::move(built));
    }
}

bool FoliageCellManager::RebuildCellAsync(const Kite::SDK::RuntimeServices* services,
                                          std::uint64_t owner,
                                          NativeFoliageVolume* volume,
                                          const std::shared_ptr<std::atomic<bool>>& volumeAliveFlag,
                                          const ScatterEnvironmentContext& env,
                                          std::int32_t cellX,
                                          std::int32_t cellZ,
                                          std::uint32_t seedOffset,
                                          std::atomic<std::uint32_t>* outCompletedCounter) {
    if (!services || !services->SubmitJob || owner == 0ull || !volume || volume->SceneId == 0ull) {
        return false;
    }
    auto* task = new AsyncCellBuildTask{};
    task->Volume = volume;
    task->VolumeAlive = volumeAliveFlag;
    task->Grid = FoliageScatterEngine::CaptureCellEnvironmentGrid(
        env, cellX, cellZ, volume->CellSizeMeters, 17u);
    task->Palette = volume->SpeciesPalette;
    task->SeedOffset = seedOffset;
    task->CompletedCounter = outCompletedCounter;

    if (!services->SubmitJob(services->User, owner, volume->SceneId,
                             &AsyncCellWork, &AsyncCellComplete, task, &AsyncCellDestroy)) {
        delete task;
        return false;
    }
    return true;
}

void FoliageCellManager::UpdateStreamingResidency(NativeFoliageVolume& volume,
                                                  const Kite::SDK::ProceduralGeometryService* procGeo,
                                                  const Kite::SDK::AssetIOService* assetIO,
                                                  std::uint64_t owner,
                                                  float observerX,
                                                  float observerZ) {
    if (!volume.EnableStreaming) {
        for (auto& cell : volume.Cells) {
            cell.Resident = true;
        }
        return;
    }

    const float inRadius = std::max(16.0f, volume.StreamInRadius);
    const float outRadius = std::max(inRadius + 16.0f, volume.StreamOutRadius);
    const float cellSize = std::max(8.0f, volume.CellSizeMeters);

    // Load cells from VFS index that fall within StreamInRadius if not already loaded
    if (volume.VfsIndex.Valid && !volume.DataPath.empty() && assetIO && owner != 0ull) {
        for (std::size_t idx = 0u; idx < volume.VfsIndex.Cells.size(); ++idx) {
            const auto& entry = volume.VfsIndex.Cells[idx];
            const float cx = (static_cast<float>(entry.CellX) + 0.5f) * cellSize;
            const float cz = (static_cast<float>(entry.CellZ) + 0.5f) * cellSize;
            const float dx = cx - observerX;
            const float dz = cz - observerZ;
            const float dist = std::sqrt(dx * dx + dz * dz);
            if (dist > inRadius) continue;
            if (FoliageSpatialCell* existing = FindCell(volume, entry.CellX, entry.CellZ)) {
                existing->Resident = true;
                continue;
            }
            FoliageSpatialCell loaded{};
            if (FoliageContainer::LoadCellFromVfs(
                    volume.DataPath.c_str(), volume.VfsIndex, idx, assetIO, owner, loaded)) {
                loaded.Resident = true;
                volume.Cells.push_back(std::move(loaded));
            }
        }
    }

    // Apply hysteresis on in-memory cells
    for (auto& cell : volume.Cells) {
        const float cx = (static_cast<float>(cell.CellX) + 0.5f) * cellSize;
        const float cz = (static_cast<float>(cell.CellZ) + 0.5f) * cellSize;
        const float dx = cx - observerX;
        const float dz = cz - observerZ;
        const float dist = std::sqrt(dx * dx + dz * dz);
        if (!cell.Resident && dist <= inRadius) {
            cell.Resident = true;
        } else if (cell.Resident && dist > outRadius) {
            cell.Resident = false;
            DestroyCellBatches(procGeo, owner, volume.SceneId, cell);
        }
    }
}

CellStreamingStats FoliageCellManager::ComputeStats(const NativeFoliageVolume& volume,
                                                    std::uint32_t pendingAsyncJobs) {
    CellStreamingStats stats{};
    stats.TotalCellCount = static_cast<std::uint32_t>(volume.Cells.size());
    for (const auto& c : volume.Cells) {
        if (c.Resident) ++stats.ResidentCellCount;
    }
    stats.PendingAsyncJobs = pendingAsyncJobs;
    return stats;
}

} // namespace KiteFoliage
