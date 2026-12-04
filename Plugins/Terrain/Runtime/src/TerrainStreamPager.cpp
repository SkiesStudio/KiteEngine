#include <KiteTerrain/TerrainStreamPager.hpp>
#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>
#include <utility>

namespace KiteTerrain {
namespace {

struct PagerJobPayload {
    std::shared_ptr<TerrainStreamPager::SharedAsyncState> AsyncState;
    std::uint32_t TerrainWidth = 0u;
    std::uint32_t TerrainDepth = 0u;
    std::uint32_t ChunkIndex = 0u;
    StreamedChunkPayload Payload;
    BuiltTerrainChunk Built;
    bool Succeeded = false;
};

std::uint64_t ComputeChunkVramBytes(const BuiltTerrainChunk& built,
                                    const StreamedChunkPayload& payload) noexcept {
    std::uint64_t vram = 0ull;
    for (const auto& lod : built.LODs) {
        vram += static_cast<std::uint64_t>(lod.Vertices.size()) * sizeof(Kite::SDK::ProceduralVertexPOD);
        vram += static_cast<std::uint64_t>(lod.Indices.size()) * sizeof(std::uint32_t);
    }
    vram += payload.Splat0RGBA.size() + payload.Splat1RGBA.size();
    return vram;
}

std::uint64_t ComputeChunkRamBytes(const BuiltTerrainChunk& built,
                                   const StreamedChunkPayload& payload) noexcept {
    std::uint64_t ram = payload.RamBytes;
    for (const auto& lod : built.LODs) {
        ram += static_cast<std::uint64_t>(lod.Vertices.size()) * sizeof(Kite::SDK::ProceduralVertexPOD);
        ram += static_cast<std::uint64_t>(lod.Indices.size()) * sizeof(std::uint32_t);
    }
    return ram;
}

float ComputeDistanceSqXZ(const Kite::SDK::Transform& xf,
                          const NativeTerrain& terrain,
                          std::uint32_t cx,
                          std::uint32_t cz,
                          const float observerPos3[3]) noexcept {
    const std::uint32_t step = (terrain.ChunkSize > 1u) ? (terrain.ChunkSize - 1u) : 1u;
    const std::uint32_t startX = cx * step;
    const std::uint32_t startZ = cz * step;
    const std::uint32_t endX = std::min(startX + step, terrain.Width - 1u);
    const std::uint32_t endZ = std::min(startZ + step, terrain.Depth - 1u);
    const float localMidX = 0.5f * static_cast<float>(startX + endX) * terrain.Spacing * xf.Scale[0];
    const float localMidZ = 0.5f * static_cast<float>(startZ + endZ) * terrain.Spacing * xf.Scale[2];
    const float worldX = xf.Position[0] + localMidX;
    const float worldZ = xf.Position[2] + localMidZ;
    const float dx = worldX - observerPos3[0];
    const float dz = worldZ - observerPos3[2];
    return dx * dx + dz * dz;
}

} // namespace

TerrainStreamPager::TerrainStreamPager()
    : m_AsyncState(std::make_shared<SharedAsyncState>()) {}

TerrainStreamPager::~TerrainStreamPager() {
    if (m_AsyncState) {
        m_AsyncState->Alive.store(false, std::memory_order_release);
    }
}

void TerrainStreamPager::Configure(const TerrainStreamingConfig& config) {
    m_Config = config;
    if (m_Config.StreamInRadius < 16.0f) m_Config.StreamInRadius = 16.0f;
    if (m_Config.MaxConcurrentLoads == 0u) m_Config.MaxConcurrentLoads = 1u;
    if (m_Config.MaxMountsPerTick == 0u) m_Config.MaxMountsPerTick = 1u;
}

float TerrainStreamPager::EffectiveStreamOutRadius() const noexcept {
    return std::max(m_Config.StreamOutRadius, m_Config.StreamInRadius + 1.25f * m_ChunkWorldSize);
}

bool TerrainStreamPager::InitializeFromVfs(const char* virtualPath,
                                             const Kite::SDK::AssetIOService* assetIO,
                                             std::uint64_t owner,
                                             NativeTerrain& terrain,
                                             const TerrainStreamingConfig& config) {
    if (!virtualPath || virtualPath[0] == '\0' || !assetIO || owner == 0u) {
        return false;
    }
    TerrainStreamIndex idx{};
    if (!TerrainContainer::LoadStreamingIndexFromVfs(virtualPath, assetIO, owner, idx) || !idx.Valid) {
        return false;
    }

    m_RawHlodBytes.clear();
    m_HlodSet.Clear();
    if (idx.HlodSize64 > 0ull) {
        if (TerrainContainer::ReadHlodSectionFromVfs(virtualPath, idx, assetIO, owner, m_RawHlodBytes) &&
            !m_RawHlodBytes.empty()) {
            (void)m_HlodSet.DeserializeSection(m_RawHlodBytes.data(), m_RawHlodBytes.size());
        }
    }

    terrain.Width = idx.Width;
    terrain.Depth = idx.Depth;
    terrain.ChunkSize = idx.ChunkSize;
    terrain.SplatResolutionPerChunk = idx.SplatResolutionPerChunk;
    terrain.Spacing = idx.Spacing;
    terrain.Elevation = idx.Elevation;
    terrain.MinHeight = idx.MinHeight;
    terrain.MaxHeight = idx.MaxHeight;
    terrain.Friction = idx.Friction;
    terrain.Restitution = idx.Restitution;
    terrain.SurfaceTag = idx.SurfaceTag.empty() ? "Terrain" : idx.SurfaceTag;
    if (!idx.MaterialPath.empty()) terrain.MaterialPath = idx.MaterialPath;
    if (!idx.Layers.empty()) terrain.Layers = idx.Layers;
    terrain.Heights.clear();
    terrain.HoleQuads.clear();
    terrain.EnsureRuntimeStorage(true);

    m_Index = std::move(idx);
    m_VfsPath = virtualPath;
    m_VfsBacked = true;
    m_ChunkWorldSize = static_cast<float>(terrain.ChunkSize - 1u) * terrain.Spacing;
    Configure(config);

    const std::uint32_t totalChunks = terrain.ChunkCount();
    m_Slots.assign(totalChunks, StreamedChunkSlot{});
    for (std::uint32_t cz = 0u; cz < m_Index.ChunksZ; ++cz) {
        for (std::uint32_t cx = 0u; cx < m_Index.ChunksX; ++cx) {
            const std::uint32_t ci = cz * m_Index.ChunksX + cx;
            m_Slots[ci].ChunkX = cx;
            m_Slots[ci].ChunkZ = cz;
        }
    }
    if (m_AsyncState) {
        m_AsyncState->Alive.store(false, std::memory_order_release);
    }
    m_AsyncState = std::make_shared<SharedAsyncState>();
    m_Stats = {};
    m_TickCounter = 0ull;
    m_Initialized = true;
    return true;
}

bool TerrainStreamPager::InitializeInMemory(NativeTerrain& terrain,
                                              const TerrainStreamingConfig& config) {
    if (!terrain.Valid() || terrain.Heights.empty()) {
        return false;
    }
    terrain.EnsureRuntimeStorage(false);
    m_Index = {};
    m_VfsPath.clear();
    m_RawHlodBytes.clear();
    m_HlodSet.Clear();
    (void)m_HlodSet.BuildFromTerrain(terrain, {});
    m_VfsBacked = false;
    m_ChunkWorldSize = static_cast<float>(terrain.ChunkSize - 1u) * terrain.Spacing;
    Configure(config);

    const std::uint32_t cxCount = terrain.ChunksX();
    const std::uint32_t czCount = terrain.ChunksZ();
    m_Slots.assign(static_cast<std::size_t>(cxCount) * czCount, StreamedChunkSlot{});
    for (std::uint32_t cz = 0u; cz < czCount; ++cz) {
        for (std::uint32_t cx = 0u; cx < cxCount; ++cx) {
            const std::uint32_t ci = cz * cxCount + cx;
            m_Slots[ci].ChunkX = cx;
            m_Slots[ci].ChunkZ = cz;
        }
    }
    if (m_AsyncState) {
        m_AsyncState->Alive.store(false, std::memory_order_release);
    }
    m_AsyncState = std::make_shared<SharedAsyncState>();
    m_Stats = {};
    m_TickCounter = 0ull;
    m_Initialized = true;
    return true;
}

bool TerrainStreamPager::BuildInMemoryPayload(const NativeTerrain& terrain,
                                              std::uint32_t chunkIndex,
                                              StreamedChunkPayload& outPayload) const {
    outPayload = {};
    const std::uint32_t cxCount = terrain.ChunksX();
    const std::uint32_t czCount = terrain.ChunksZ();
    if (cxCount == 0u || chunkIndex >= cxCount * czCount || terrain.Heights.empty()) {
        return false;
    }
    const std::uint32_t cx = chunkIndex % cxCount;
    const std::uint32_t cz = chunkIndex / cxCount;
    const std::uint32_t step = terrain.ChunkSize - 1u;
    const std::uint32_t startX = cx * step;
    const std::uint32_t startZ = cz * step;

    outPayload.ChunkIndex = chunkIndex;
    outPayload.ChunkX = cx;
    outPayload.ChunkZ = cz;
    outPayload.ChunkSide = terrain.ChunkSize;
    outPayload.SplatResolution = terrain.SplatResolutionPerChunk;
    outPayload.Spacing = terrain.Spacing;
    outPayload.Elevation = terrain.Elevation;
    outPayload.LocalHeights.resize(static_cast<std::size_t>(terrain.ChunkSize) * terrain.ChunkSize, 0.0f);

    float minY = 1e20f;
    float maxY = -1e20f;
    for (std::uint32_t lz = 0u; lz < terrain.ChunkSize; ++lz) {
        const std::uint32_t gz = std::min(startZ + lz, terrain.Depth - 1u);
        for (std::uint32_t lx = 0u; lx < terrain.ChunkSize; ++lx) {
            const std::uint32_t gx = std::min(startX + lx, terrain.Width - 1u);
            const float h = terrain.Heights[static_cast<std::size_t>(gz) * terrain.Width + gx];
            minY = std::min(minY, h);
            maxY = std::max(maxY, h);
            outPayload.LocalHeights[static_cast<std::size_t>(lz) * terrain.ChunkSize + lx] = h;
        }
    }
    outPayload.MinY = minY;
    outPayload.MaxY = maxY;

    const std::uint32_t qSide = terrain.ChunkSize - 1u;
    outPayload.LocalHoles.assign(static_cast<std::size_t>(qSide) * qSide, 0u);
    if (!terrain.HoleQuads.empty()) {
        const std::uint32_t quadStride = terrain.Width - 1u;
        for (std::uint32_t lqz = 0u; lqz < qSide; ++lqz) {
            const std::uint32_t gqz = startZ + lqz;
            if (gqz + 1u >= terrain.Depth) continue;
            for (std::uint32_t lqx = 0u; lqx < qSide; ++lqx) {
                const std::uint32_t gqx = startX + lqx;
                if (gqx + 1u >= terrain.Width) continue;
                const std::size_t hIdx = static_cast<std::size_t>(gqz) * quadStride + gqx;
                if (hIdx < terrain.HoleQuads.size()) {
                    outPayload.LocalHoles[static_cast<std::size_t>(lqz) * qSide + lqx] = terrain.HoleQuads[hIdx];
                }
            }
        }
    }
    if (chunkIndex < terrain.Chunks.size()) {
        outPayload.Splat0RGBA = terrain.Chunks[chunkIndex].Splat0RGBA;
        outPayload.Splat1RGBA = terrain.Chunks[chunkIndex].Splat1RGBA;
    }
    outPayload.RamBytes =
        outPayload.LocalHeights.size() * sizeof(float) +
        outPayload.LocalHoles.size() +
        outPayload.Splat0RGBA.size() +
        outPayload.Splat1RGBA.size();
    return true;
}

void TerrainStreamPager::EvictChunk(std::uint32_t chunkIdx,
                                    const Kite::SDK::ProceduralGeometryService* procGeo,
                                    std::uint64_t owner,
                                    NativeTerrain& terrain,
                                    const ChunkEventFn& onChunkEvicted) {
    if (chunkIdx >= m_Slots.size()) return;
    auto& slot = m_Slots[chunkIdx];
    if (slot.State != ChunkResidencyState::Resident) return;

    if (onChunkEvicted) {
        onChunkEvicted(chunkIdx, slot);
    }

    if (slot.ProxyId != 0u) {
        TerrainMeshBuilder::DestroySingleChunkProxy(procGeo, owner, terrain.SceneId, slot.ProxyId);
    }
    if (chunkIdx < terrain.Chunks.size()) {
        terrain.Chunks[chunkIdx].RenderProxyId = 0u;
    }

    m_Stats.CurrentRamBytes = (m_Stats.CurrentRamBytes >= slot.RamBytes) ? (m_Stats.CurrentRamBytes - slot.RamBytes) : 0ull;
    m_Stats.CurrentVramBytes = (m_Stats.CurrentVramBytes >= slot.VramBytes) ? (m_Stats.CurrentVramBytes - slot.VramBytes) : 0ull;
    if (m_Stats.ResidentChunkCount > 0u) --m_Stats.ResidentChunkCount;
    ++m_Stats.EvictedTotalCount;

    slot.State = ChunkResidencyState::Unloaded;
    slot.RamBytes = 0ull;
    slot.VramBytes = 0ull;
    slot.ProxyId = 0ull;
    slot.Payload = {};
}

void TerrainStreamPager::ReportMemoryTelemetry(const Kite::SDK::SimulationScaleService* simScale,
                                               std::uint64_t owner) const {
    if (!simScale || owner == 0u ||
        simScale->StructSize < sizeof(Kite::SDK::SimulationScaleService) ||
        !simScale->ReportMemoryDomainGauge) {
        return;
    }
    (void)simScale->ReportMemoryDomainGauge(
        simScale->User, owner, "WorldStreamingChunks", m_Stats.CurrentRamBytes + m_Stats.CurrentVramBytes);
}

void TerrainStreamPager::Tick(const Kite::SDK::RuntimeServices* services,
                              const Kite::SDK::ProceduralGeometryService* procGeo,
                              const Kite::SDK::SimulationScaleService* simScale,
                              const Kite::SDK::AssetIOService* assetIO,
                              std::uint64_t owner,
                              NativeTerrain& terrain,
                              const Kite::SDK::Transform& terrainXf,
                              const float observerPos3[3],
                              const ChunkEventFn& onChunkMounted,
                              const ChunkEventFn& onChunkEvicted) {
    if (!m_Initialized || !m_Config.Enabled || m_Slots.empty() || !observerPos3) {
        return;
    }

    ++m_TickCounter;
    const float inR = m_Config.StreamInRadius;
    const float inRSq = inR * inR;
    const float outR = EffectiveStreamOutRadius();
    const float outRSq = outR * outR;
    const std::uint32_t totalChunks = static_cast<std::uint32_t>(m_Slots.size());

    // 1. Drain completed async chunk mesh builds queued from worker threads
    if (m_AsyncState) {
        std::uint32_t mountsThisTick = 0u;
        while (!m_AsyncState->CompletedQueue.empty() && mountsThisTick < m_Config.MaxMountsPerTick) {
            auto item = std::move(m_AsyncState->CompletedQueue.front());
            m_AsyncState->CompletedQueue.pop_front();
            if (item.ChunkIndex >= totalChunks) continue;

            auto& slot = m_Slots[item.ChunkIndex];
            if (!item.Succeeded) {
                slot.State = ChunkResidencyState::Unloaded;
                continue;
            }
            const float dSq = ComputeDistanceSqXZ(terrainXf, terrain, slot.ChunkX, slot.ChunkZ, observerPos3);
            if (dSq > outRSq) {
                slot.State = ChunkResidencyState::Unloaded;
                continue;
            }

            if (procGeo) {
                TerrainMeshBuilder::EnsureMaterialArrays(procGeo, owner, terrain);
                slot.ProxyId = TerrainMeshBuilder::UploadSingleChunkProxy(
                    procGeo, owner, terrain, item.Built, slot.ProxyId);
                if (item.ChunkIndex < terrain.Chunks.size()) {
                    terrain.Chunks[item.ChunkIndex].RenderProxyId = slot.ProxyId;
                }
            }
            slot.WorldBoundsMin = {
                terrainXf.Position[0] + item.Built.LocalBoundsMin[0] * terrainXf.Scale[0],
                terrainXf.Position[1] + item.Built.LocalBoundsMin[1] * terrainXf.Scale[1],
                terrainXf.Position[2] + item.Built.LocalBoundsMin[2] * terrainXf.Scale[2]
            };
            slot.WorldBoundsMax = {
                terrainXf.Position[0] + item.Built.LocalBoundsMax[0] * terrainXf.Scale[0],
                terrainXf.Position[1] + item.Built.LocalBoundsMax[1] * terrainXf.Scale[1],
                terrainXf.Position[2] + item.Built.LocalBoundsMax[2] * terrainXf.Scale[2]
            };
            slot.RamBytes = ComputeChunkRamBytes(item.Built, item.Payload);
            slot.VramBytes = ComputeChunkVramBytes(item.Built, item.Payload);
            slot.LastUsedTick = m_TickCounter;
            slot.Payload = std::move(item.Payload);
            slot.State = ChunkResidencyState::Resident;

            m_Stats.CurrentRamBytes += slot.RamBytes;
            m_Stats.CurrentVramBytes += slot.VramBytes;
            m_Stats.PeakRamBytes = std::max(m_Stats.PeakRamBytes, m_Stats.CurrentRamBytes);
            m_Stats.PeakVramBytes = std::max(m_Stats.PeakVramBytes, m_Stats.CurrentVramBytes);
            ++m_Stats.ResidentChunkCount;
            ++m_Stats.LoadedTotalCount;
            ++mountsThisTick;

            if (onChunkMounted) {
                onChunkMounted(item.ChunkIndex, slot);
            }
        }
        m_Stats.PendingLoadCount = m_AsyncState->PendingJobs +
                                   static_cast<std::uint32_t>(m_AsyncState->CompletedQueue.size());
    }

    // 2. Touch in-radius resident chunks and evict out-of-hysteresis chunks
    for (std::uint32_t ci = 0u; ci < totalChunks; ++ci) {
        auto& slot = m_Slots[ci];
        if (slot.State != ChunkResidencyState::Resident) continue;
        const float dSq = ComputeDistanceSqXZ(terrainXf, terrain, slot.ChunkX, slot.ChunkZ, observerPos3);
        if (dSq <= inRSq) {
            slot.LastUsedTick = m_TickCounter;
        } else if (dSq > outRSq) {
            EvictChunk(ci, procGeo, owner, terrain, onChunkEvicted);
        }
    }

    // 3. Dispatch new chunk loads sorted nearest-first within StreamInRadius
    const std::uint32_t inFlight = m_AsyncState
        ? (m_AsyncState->PendingJobs + static_cast<std::uint32_t>(m_AsyncState->CompletedQueue.size()))
        : 0u;
    if (inFlight < m_Config.MaxConcurrentLoads && services && services->SubmitJob && terrain.SceneId != 0u) {
        struct Candidate {
            std::uint32_t Index;
            float DistSq;
        };
        std::vector<Candidate> candidates;
        for (std::uint32_t ci = 0u; ci < totalChunks; ++ci) {
            if (m_Slots[ci].State != ChunkResidencyState::Unloaded) continue;
            const float dSq = ComputeDistanceSqXZ(terrainXf, terrain, m_Slots[ci].ChunkX, m_Slots[ci].ChunkZ, observerPos3);
            if (dSq <= inRSq) {
                candidates.push_back(Candidate{ci, dSq});
            }
        }
        std::sort(candidates.begin(), candidates.end(),
                  [](const Candidate& a, const Candidate& b) { return a.DistSq < b.DistSq; });

        std::uint32_t budgetSlots = m_Config.MaxConcurrentLoads - inFlight;
        for (const auto& cand : candidates) {
            if (budgetSlots == 0u) break;
            // ReadVfsBinaryRange + LZ4 decompression run strictly on the main thread
            StreamedChunkPayload payload{};
            const bool readOk = m_VfsBacked
                ? TerrainContainer::LoadChunkPayloadRangeFromVfs(m_VfsPath.c_str(), m_Index, cand.Index, assetIO, owner, payload)
                : BuildInMemoryPayload(terrain, cand.Index, payload);
            if (!readOk) continue;

            auto job = std::make_unique<PagerJobPayload>();
            job->AsyncState = m_AsyncState;
            job->TerrainWidth = terrain.Width;
            job->TerrainDepth = terrain.Depth;
            job->ChunkIndex = cand.Index;
            job->Payload = std::move(payload);

            auto workFn = [](void* raw) {
                auto* j = static_cast<PagerJobPayload*>(raw);
                if (!j) return;
                j->Built = TerrainMeshBuilder::BuildChunkFromPayload(j->TerrainWidth, j->TerrainDepth, j->Payload);
                j->Succeeded = true;
            };
            auto completeFn = [](void* raw) {
                auto* j = static_cast<PagerJobPayload*>(raw);
                if (!j || !j->AsyncState || !j->AsyncState->Alive.load(std::memory_order_acquire)) return;
                if (j->AsyncState->PendingJobs > 0u) --j->AsyncState->PendingJobs;
                CompletedBuildItem item{};
                item.ChunkIndex = j->ChunkIndex;
                item.Payload = std::move(j->Payload);
                item.Built = std::move(j->Built);
                item.Succeeded = j->Succeeded;
                j->AsyncState->CompletedQueue.push_back(std::move(item));
            };
            auto destroyFn = [](void* raw) {
                delete static_cast<PagerJobPayload*>(raw);
            };

            m_Slots[cand.Index].State = ChunkResidencyState::InFlight;
            ++m_AsyncState->PendingJobs;
            PagerJobPayload* rawJob = job.release();
            if (!services->SubmitJob(services->User, owner, terrain.SceneId, workFn, completeFn, rawJob, destroyFn)) {
                if (m_AsyncState->PendingJobs > 0u) --m_AsyncState->PendingJobs;
                m_Slots[cand.Index].State = ChunkResidencyState::Unloaded;
                delete rawJob;
            } else {
                --budgetSlots;
            }
        }
        m_Stats.PendingLoadCount = m_AsyncState->PendingJobs +
                                   static_cast<std::uint32_t>(m_AsyncState->CompletedQueue.size());
    }

    // 4. Enforce strict RAM & VRAM LRU budgets
    while ((m_Stats.CurrentRamBytes > m_Config.RamBudgetBytes ||
            m_Stats.CurrentVramBytes > m_Config.VramBudgetBytes) &&
           m_Stats.ResidentChunkCount > 0u) {
        std::uint32_t victimIdx = totalChunks;
        std::uint64_t oldestTick = std::numeric_limits<std::uint64_t>::max();
        float farthestSq = -1.0f;
        for (std::uint32_t ci = 0u; ci < totalChunks; ++ci) {
            const auto& slot = m_Slots[ci];
            if (slot.State != ChunkResidencyState::Resident) continue;
            const float dSq = ComputeDistanceSqXZ(terrainXf, terrain, slot.ChunkX, slot.ChunkZ, observerPos3);
            if (slot.LastUsedTick < oldestTick ||
                (slot.LastUsedTick == oldestTick && dSq > farthestSq)) {
                oldestTick = slot.LastUsedTick;
                farthestSq = dSq;
                victimIdx = ci;
            }
        }
        if (victimIdx >= totalChunks) break;
        EvictChunk(victimIdx, procGeo, owner, terrain, onChunkEvicted);
    }

    ReportMemoryTelemetry(simScale, owner);
    if (simScale && owner != 0u && terrain.SceneId != 0u &&
        simScale->StructSize >= sizeof(Kite::SDK::SimulationScaleService) &&
        simScale->SetStreamingResidencyBounds) {
        (void)simScale->SetStreamingResidencyBounds(
            simScale->User, owner, terrain.SceneId,
            observerPos3, m_Config.StreamInRadius, EffectiveStreamOutRadius());
    }
    SyncHlodVisibility(procGeo, owner, terrain);
}

void TerrainStreamPager::SyncHlodVisibility(const Kite::SDK::ProceduralGeometryService* procGeo,
                                            std::uint64_t owner,
                                            const NativeTerrain& terrain) {
    if (!m_Initialized || !m_Config.Enabled) {
        m_Stats.ResidentHlodCount = 0u;
        return;
    }
    const std::uint32_t cxCount = terrain.ChunksX();
    const std::uint32_t czCount = terrain.ChunksZ();
    std::uint32_t visibleHlod = 0u;
    m_HlodSet.SyncVisibility(procGeo, owner, terrain, cxCount, czCount, BuildResidentMask(), visibleHlod);
    m_Stats.ResidentHlodCount = visibleHlod;
}

void TerrainStreamPager::Shutdown(const Kite::SDK::ProceduralGeometryService* procGeo,
                                  const Kite::SDK::SimulationScaleService* simScale,
                                  std::uint64_t owner,
                                  NativeTerrain& terrain,
                                  const ChunkEventFn& onChunkEvicted) {
    if (m_AsyncState) {
        m_AsyncState->Alive.store(false, std::memory_order_release);
        m_AsyncState->CompletedQueue.clear();
        m_AsyncState->PendingJobs = 0u;
    }
    for (std::uint32_t ci = 0u; ci < static_cast<std::uint32_t>(m_Slots.size()); ++ci) {
        if (m_Slots[ci].State == ChunkResidencyState::Resident) {
            EvictChunk(ci, procGeo, owner, terrain, onChunkEvicted);
        }
    }
    m_HlodSet.DestroyHandles(procGeo, owner, terrain.SceneId);
    m_Stats.PendingLoadCount = 0u;
    m_Stats.ResidentHlodCount = 0u;
    m_Stats.CurrentRamBytes = 0ull;
    m_Stats.CurrentVramBytes = 0ull;
    ReportMemoryTelemetry(simScale, owner);
    m_Slots.clear();
    m_Initialized = false;
}

bool TerrainStreamPager::IsChunkResident(std::uint32_t chunkIndex) const noexcept {
    return chunkIndex < m_Slots.size() && m_Slots[chunkIndex].State == ChunkResidencyState::Resident;
}

const StreamedChunkSlot* TerrainStreamPager::GetChunkSlot(std::uint32_t chunkIndex) const noexcept {
    return (chunkIndex < m_Slots.size()) ? &m_Slots[chunkIndex] : nullptr;
}

std::vector<bool> TerrainStreamPager::BuildResidentMask() const {
    std::vector<bool> mask(m_Slots.size(), false);
    for (std::size_t i = 0u; i < m_Slots.size(); ++i) {
        mask[i] = (m_Slots[i].State == ChunkResidencyState::Resident);
    }
    return mask;
}

} // namespace KiteTerrain
