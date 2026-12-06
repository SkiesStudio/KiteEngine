#include <KiteFoliage/FoliageCellManager.hpp>

#include <algorithm>
#include <cmath>
#include <mutex>
#include <unordered_set>

namespace KiteFoliage {
namespace {

std::uint64_t PackCellKey(std::int32_t cellX, std::int32_t cellZ) noexcept {
    return (static_cast<std::uint64_t>(static_cast<std::uint32_t>(cellX)) << 32u) |
           static_cast<std::uint64_t>(static_cast<std::uint32_t>(cellZ));
}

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

struct AsyncCellLoadTask {
    NativeFoliageVolume* Volume = nullptr;
    std::shared_ptr<std::atomic<bool>> VolumeAlive;
    std::string DataPath;
    FoliageVfsIndex Index;
    std::size_t EntryIndex = 0u;
    const Kite::SDK::AssetIOService* AssetIO = nullptr;
    std::uint64_t Owner = 0ull;
    std::int32_t CellX = 0;
    std::int32_t CellZ = 0;
    std::atomic<std::uint32_t>* PendingCounter = nullptr;
    FoliageSpatialCell LoadedCell{};
    bool Succeeded = false;
};

std::mutex g_InFlightLoadMutex;
std::unordered_set<std::uint64_t> g_InFlightCellLoads;

std::uint64_t MakeFlightKey(const NativeFoliageVolume* vol, std::int32_t cx, std::int32_t cz) noexcept {
    const auto vh = reinterpret_cast<std::uintptr_t>(vol);
    return static_cast<std::uint64_t>(vh) ^ PackCellKey(cx, cz);
}

void AsyncCellWork(void* raw) noexcept {
    auto* task = static_cast<AsyncCellBuildTask*>(raw);
    if (!task) {
        return;
    }
    task->Succeeded = FoliageScatterEngine::ScatterCellFromGrid(
        task->Grid, task->Palette, task->SeedOffset, task->BuiltCell);
}

void AsyncCellComplete(void* raw) noexcept {
    auto* task = static_cast<AsyncCellBuildTask*>(raw);
    if (!task) {
        return;
    }
    if (task->Volume && task->VolumeAlive && task->VolumeAlive->load(std::memory_order_acquire) && task->Succeeded) {
        const auto* ov = FoliageContainer::FindOrCreateOverride(
            task->Volume->Overrides, task->BuiltCell.CellX, task->BuiltCell.CellZ, false);
        FoliageContainer::MergeProceduralCellWithOverrides(task->BuiltCell, ov, task->Volume->SpeciesPalette);
        FoliageCellManager::MergeBuiltCell(*task->Volume, std::move(task->BuiltCell));
        ++task->Volume->ContentRevision;
    }
    if (task->CompletedCounter) {
        task->CompletedCounter->fetch_add(1u, std::memory_order_release);
    }
}

void AsyncCellDestroy(void* raw) noexcept {
    delete static_cast<AsyncCellBuildTask*>(raw);
}

void AsyncLoadWork(void* raw) noexcept {
    auto* task = static_cast<AsyncCellLoadTask*>(raw);
    if (!task) {
        return;
    }
    task->Succeeded = FoliageContainer::LoadCellFromVfs(
        task->DataPath.c_str(), task->Index, task->EntryIndex,
        task->AssetIO, task->Owner, task->LoadedCell);
}

void AsyncLoadComplete(void* raw) noexcept {
    auto* task = static_cast<AsyncCellLoadTask*>(raw);
    if (!task) {
        return;
    }
    {
        std::lock_guard<std::mutex> lock(g_InFlightLoadMutex);
        g_InFlightCellLoads.erase(MakeFlightKey(task->Volume, task->CellX, task->CellZ));
    }
    if (task->Volume && task->VolumeAlive && task->VolumeAlive->load(std::memory_order_acquire) && task->Succeeded) {
        task->LoadedCell.Resident = true;
        const auto* ov = FoliageContainer::FindOrCreateOverride(
            task->Volume->Overrides, task->LoadedCell.CellX, task->LoadedCell.CellZ, false);
        FoliageContainer::MergeProceduralCellWithOverrides(task->LoadedCell, ov, task->Volume->SpeciesPalette);
        FoliageCellManager::MergeBuiltCell(*task->Volume, std::move(task->LoadedCell));
        ++task->Volume->ContentRevision;
    }
    if (task->PendingCounter && task->PendingCounter->load(std::memory_order_acquire) > 0u) {
        task->PendingCounter->fetch_sub(1u, std::memory_order_release);
    }
}

void AsyncLoadDestroy(void* raw) noexcept {
    delete static_cast<AsyncCellLoadTask*>(raw);
}

void DestroyCellBatchesAndReclaimRam(const Kite::SDK::ProceduralGeometryService* procGeo,
                                     std::uint64_t owner,
                                     std::uint64_t sceneId,
                                     FoliageSpatialCell& cell,
                                     bool reclaimCpuMemory) {
    if (procGeo && procGeo->DestroyInstancedBatch && owner != 0ull && sceneId != 0ull) {
        for (auto& sp : cell.Species) {
            if (sp.BatchId != 0ull) {
                procGeo->DestroyInstancedBatch(procGeo->User, owner, sceneId, sp.BatchId);
                sp.BatchId = 0ull;
            }
        }
    }
    if (reclaimCpuMemory) {
        for (auto& sp : cell.Species) {
            sp.Instances.clear();
            sp.Instances.shrink_to_fit();
            sp.VisibilityBitmask.clear();
            sp.VisibilityBitmask.shrink_to_fit();
        }
        cell.Species.clear();
        cell.Species.shrink_to_fit();
    }
    cell.BatchId = 0ull;
}

} // namespace

FoliageSpatialCell* FoliageCellManager::FindCell(NativeFoliageVolume& volume, std::int32_t cellX, std::int32_t cellZ) {
    for (auto& c : volume.Cells) {
        if (c.CellX == cellX && c.CellZ == cellZ) {
            return &c;
        }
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
    UpdateStreamingResidencyD(volume, nullptr, procGeo, assetIO, owner,
                              static_cast<double>(observerX), static_cast<double>(observerZ),
                              false, nullptr);
}

void FoliageCellManager::UpdateStreamingResidencyD(NativeFoliageVolume& volume,
                                                   const Kite::SDK::RuntimeServices* services,
                                                   const Kite::SDK::ProceduralGeometryService* procGeo,
                                                   const Kite::SDK::AssetIOService* assetIO,
                                                   std::uint64_t owner,
                                                   double observerX,
                                                   double observerZ,
                                                   bool asyncLoad,
                                                   std::atomic<std::uint32_t>* outPendingJobs) {
    if (!volume.EnableStreaming) {
        for (auto& cell : volume.Cells) {
            if (!cell.Resident) {
                cell.Resident = true;
                ++volume.ContentRevision;
            }
        }
        return;
    }

    const double inRadius = static_cast<double>(std::max(16.0f, volume.StreamInRadius));
    const double outRadius = static_cast<double>(std::max(static_cast<float>(inRadius) + 16.0f, volume.StreamOutRadius));
    const double cellSize = static_cast<double>(std::max(8.0f, volume.CellSizeMeters));
    bool stateChanged = false;

    if (volume.VfsIndex.Valid && !volume.DataPath.empty() && assetIO && owner != 0ull) {
        for (std::size_t idx = 0u; idx < volume.VfsIndex.Cells.size(); ++idx) {
            const auto& entry = volume.VfsIndex.Cells[idx];
            const double cx = (static_cast<double>(entry.CellX) + 0.5) * cellSize;
            const double cz = (static_cast<double>(entry.CellZ) + 0.5) * cellSize;
            const double dist = std::hypot(cx - observerX, cz - observerZ);
            if (dist > inRadius) {
                continue;
            }

            FoliageSpatialCell* existing = FindCell(volume, entry.CellX, entry.CellZ);
            if (existing && !existing->Species.empty()) {
                if (!existing->Resident) {
                    existing->Resident = true;
                    stateChanged = true;
                }
                continue;
            }

            if (asyncLoad && services && services->SubmitJob && volume.SceneId != 0ull) {
                const std::uint64_t fkey = MakeFlightKey(&volume, entry.CellX, entry.CellZ);
                {
                    std::lock_guard<std::mutex> lock(g_InFlightLoadMutex);
                    if (g_InFlightCellLoads.find(fkey) != g_InFlightCellLoads.end()) {
                        continue;
                    }
                    g_InFlightCellLoads.insert(fkey);
                }
                auto* task = new AsyncCellLoadTask{};
                task->Volume = &volume;
                task->VolumeAlive = volume.VolumeAlive;
                task->DataPath = volume.DataPath;
                task->Index = volume.VfsIndex;
                task->EntryIndex = idx;
                task->AssetIO = assetIO;
                task->Owner = owner;
                task->CellX = entry.CellX;
                task->CellZ = entry.CellZ;
                task->PendingCounter = outPendingJobs;
                if (outPendingJobs) {
                    outPendingJobs->fetch_add(1u, std::memory_order_release);
                }
                if (!services->SubmitJob(services->User, owner, volume.SceneId,
                                         &AsyncLoadWork, &AsyncLoadComplete, task, &AsyncLoadDestroy)) {
                    {
                        std::lock_guard<std::mutex> lock(g_InFlightLoadMutex);
                        g_InFlightCellLoads.erase(fkey);
                    }
                    if (outPendingJobs) {
                        outPendingJobs->fetch_sub(1u, std::memory_order_release);
                    }
                    delete task;
                }
            } else {
                FoliageSpatialCell loaded{};
                if (FoliageContainer::LoadCellFromVfs(
                        volume.DataPath.c_str(), volume.VfsIndex, idx, assetIO, owner, loaded)) {
                    loaded.Resident = true;
                    const auto* ov = FoliageContainer::FindOrCreateOverride(
                        volume.Overrides, loaded.CellX, loaded.CellZ, false);
                    FoliageContainer::MergeProceduralCellWithOverrides(loaded, ov, volume.SpeciesPalette);
                    MergeBuiltCell(volume, std::move(loaded));
                    stateChanged = true;
                }
            }
        }
    }

    const bool canEvictRam = volume.VfsIndex.Valid && !volume.DataPath.empty();
    for (auto& cell : volume.Cells) {
        const double cx = (static_cast<double>(cell.CellX) + 0.5) * cellSize;
        const double cz = (static_cast<double>(cell.CellZ) + 0.5) * cellSize;
        const double dist = std::hypot(cx - observerX, cz - observerZ);
        if (!cell.Resident && dist <= inRadius) {
            cell.Resident = true;
            stateChanged = true;
        } else if (cell.Resident && dist > outRadius) {
            cell.Resident = false;
            DestroyCellBatchesAndReclaimRam(procGeo, owner, volume.SceneId, cell, canEvictRam);
            stateChanged = true;
        }
    }

    if (stateChanged) {
        ++volume.ContentRevision;
    }
}

CellStreamingStats FoliageCellManager::ComputeStats(const NativeFoliageVolume& volume,
                                                    std::uint32_t pendingAsyncJobs) {
    CellStreamingStats stats{};
    stats.TotalCellCount = static_cast<std::uint32_t>(volume.Cells.size());
    for (const auto& c : volume.Cells) {
        if (c.Resident) {
            ++stats.ResidentCellCount;
        }
    }
    stats.PendingAsyncJobs = pendingAsyncJobs;
    return stats;
}

} // namespace KiteFoliage
