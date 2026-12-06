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
    std::shared_ptr<const TerrainStreamIndex> SharedIndex;
    std::string VfsPath;
    const Kite::SDK::AssetIOService* AssetIO = nullptr;
    std::uint64_t Owner = 0u;
    bool VfsBacked = false;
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

double ComputeDistanceSqXZD(const double terrainOriginD[3],
                                  const Kite::SDK::Transform& xf,
                                  const NativeTerrain& terrain,
                                  std::uint32_t cx,
                                  std::uint32_t cz,
                                  const double observerPosD[3]) noexcept {
    const std::uint32_t step = (terrain.ChunkSize > 1u) ? (terrain.ChunkSize - 1u) : 1u;
    const std::uint32_t startX = cx * step;
    const std::uint32_t startZ = cz * step;
    const std::uint32_t endX = std::min(startX + step, terrain.Width - 1u);
    const std::uint32_t endZ = std::min(startZ + step, terrain.Depth - 1u);
    const double localMidX = 0.5 * static_cast<double>(startX + endX) * static_cast<double>(terrain.Spacing) * static_cast<double>(xf.Scale[0]);
    const double localMidZ = 0.5 * static_cast<double>(startZ + endZ) * static_cast<double>(terrain.Spacing) * static_cast<double>(xf.Scale[2]);
    const double ox = terrainOriginD ? terrainOriginD[0] : static_cast<double>(xf.Position[0]);
    const double oz = terrainOriginD ? terrainOriginD[2] : static_cast<double>(xf.Position[2]);
    const double dx = (ox + localMidX) - observerPosD[0];
    const double dz = (oz + localMidZ) - observerPosD[2];
    return dx * dx + dz * dz;
}

float ComputeDistanceSqXZ(const Kite::SDK::Transform& xf,
                          const NativeTerrain& terrain,
                          std::uint32_t cx,
                          std::uint32_t cz,
                          const float observerPos3[3]) noexcept {
    const double obsD[3]{ observerPos3[0], observerPos3[1], observerPos3[2] };
    return static_cast<float>(ComputeDistanceSqXZD(nullptr, xf, terrain, cx, cz, obsD));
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
    if (m_HlodSet.GetSuperChunks().empty()) {
        if (TerrainContainer::LoadHlodSectionFromManifestOrSidecarVfs(virtualPath, assetIO, owner, m_RawHlodBytes) &&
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
    m_SharedIndex = std::make_shared<const TerrainStreamIndex>(m_Index);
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
    m_SharedIndex.reset();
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

    auto readGlobalH = [&](std::int64_t gx, std::int64_t gz) noexcept -> float {
        const std::uint32_t cxClamped = static_cast<std::uint32_t>(std::clamp<std::int64_t>(gx, 0, terrain.Width - 1u));
        const std::uint32_t czClamped = static_cast<std::uint32_t>(std::clamp<std::int64_t>(gz, 0, terrain.Depth - 1u));
        return terrain.Heights[static_cast<std::size_t>(czClamped) * terrain.Width + cxClamped];
    };
    const std::uint32_t endX = std::min(startX + step, terrain.Width - 1u);
    const std::uint32_t endZ = std::min(startZ + step, terrain.Depth - 1u);
    outPayload.HaloWest.resize(terrain.ChunkSize);
    outPayload.HaloEast.resize(terrain.ChunkSize);
    outPayload.HaloSouth.resize(terrain.ChunkSize);
    outPayload.HaloNorth.resize(terrain.ChunkSize);
    for (std::uint32_t i = 0u; i < terrain.ChunkSize; ++i) {
        const std::int64_t gz = static_cast<std::int64_t>(startZ) + i;
        const std::int64_t gx = static_cast<std::int64_t>(startX) + i;
        outPayload.HaloWest[i]  = readGlobalH(static_cast<std::int64_t>(startX) - 1, gz);
        outPayload.HaloEast[i]  = readGlobalH(static_cast<std::int64_t>(endX) + 1, gz);
        outPayload.HaloSouth[i] = readGlobalH(gx, static_cast<std::int64_t>(startZ) - 1);
        outPayload.HaloNorth[i] = readGlobalH(gx, static_cast<std::int64_t>(endZ) + 1);
    }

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
    terrain.SplatPool.ReleaseSlice(chunkIdx);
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
    if (!observerPos3) return;
    const double obsD[3]{ observerPos3[0], observerPos3[1], observerPos3[2] };
    const double originD[3]{ terrainXf.Position[0], terrainXf.Position[1], terrainXf.Position[2] };
    TickD(services, procGeo, simScale, assetIO, owner, terrain, originD, terrainXf, obsD, onChunkMounted, onChunkEvicted);
}

void TerrainStreamPager::TickD(const Kite::SDK::RuntimeServices* services,
                               const Kite::SDK::ProceduralGeometryService* procGeo,
                               const Kite::SDK::SimulationScaleService* simScale,
                               const Kite::SDK::AssetIOService* assetIO,
                               std::uint64_t owner,
                               NativeTerrain& terrain,
                               const double terrainOriginD[3],
                               const Kite::SDK::Transform& terrainXf,
                               const double observerPosD[3],
                               const ChunkEventFn& onChunkMounted,
                               const ChunkEventFn& onChunkEvicted) {
    if (!m_Initialized || !m_Config.Enabled || m_Slots.empty() || !observerPosD) {
        return;
    }

    ++m_TickCounter;
    const double inR = static_cast<double>(m_Config.StreamInRadius);
    const double inRSq = inR * inR;
    const double outR = static_cast<double>(EffectiveStreamOutRadius());
    const double outRSq = outR * outR;
    const std::uint32_t totalChunks = static_cast<std::uint32_t>(m_Slots.size());
    const float observerPosF[3]{
        static_cast<float>(observerPosD[0]),
        static_cast<float>(observerPosD[1]),
        static_cast<float>(observerPosD[2])
    };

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
            const double dSq = ComputeDistanceSqXZD(terrainOriginD, terrainXf, terrain, slot.ChunkX, slot.ChunkZ, observerPosD);
            if (dSq > outRSq) {
                slot.State = ChunkResidencyState::Unloaded;
                continue;
            }

            if (procGeo) {
                slot.ProxyId = TerrainMeshBuilder::UploadSingleChunkProxy(
                    procGeo, owner, terrain, item.Built, slot.ProxyId, &item.Payload, assetIO);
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
        const double dSq = ComputeDistanceSqXZD(terrainOriginD, terrainXf, terrain, slot.ChunkX, slot.ChunkZ, observerPosD);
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
            double DistSq;
        };
        std::vector<Candidate> candidates;
        for (std::uint32_t ci = 0u; ci < totalChunks; ++ci) {
            if (m_Slots[ci].State != ChunkResidencyState::Unloaded) continue;
            const double dSq = ComputeDistanceSqXZD(terrainOriginD, terrainXf, terrain, m_Slots[ci].ChunkX, m_Slots[ci].ChunkZ, observerPosD);
            if (dSq <= inRSq) {
                candidates.push_back(Candidate{ci, dSq});
            }
        }
        std::sort(candidates.begin(), candidates.end(),
                  [](const Candidate& a, const Candidate& b) { return a.DistSq < b.DistSq; });

        std::uint32_t budgetSlots = m_Config.MaxConcurrentLoads - inFlight;
        for (const auto& cand : candidates) {
            if (budgetSlots == 0u) break;

            auto job = std::make_unique<PagerJobPayload>();
            job->AsyncState = m_AsyncState;
            job->VfsBacked = m_VfsBacked;
            job->TerrainWidth = terrain.Width;
            job->TerrainDepth = terrain.Depth;
            job->ChunkIndex = cand.Index;

            if (m_VfsBacked) {
                // Zero main-thread disk I/O or LZ4 decompression: worker thread performs both.
                job->SharedIndex = m_SharedIndex;
                job->VfsPath = m_VfsPath;
                job->AssetIO = assetIO;
                job->Owner = owner;
            } else {
                if (!BuildInMemoryPayload(terrain, cand.Index, job->Payload)) continue;
            }

            auto workFn = [](void* raw) {
                auto* j = static_cast<PagerJobPayload*>(raw);
                if (!j) return;
                if (j->VfsBacked) {
                    if (!j->SharedIndex || !j->AssetIO ||
                        !TerrainContainer::LoadChunkPayloadRangeFromVfs(
                            j->VfsPath.c_str(), *j->SharedIndex, j->ChunkIndex, j->AssetIO, j->Owner, j->Payload)) {
                        j->Succeeded = false;
                        return;
                    }
                    if (j->AsyncState) {
                        j->AsyncState->WorkerIoCount.fetch_add(1ull, std::memory_order_relaxed);
                        j->AsyncState->WorkerIoBytes.fetch_add(j->Payload.RamBytes, std::memory_order_relaxed);
                    }
                }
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

    if (m_AsyncState) {
        m_Stats.WorkerIoCount = m_AsyncState->WorkerIoCount.load(std::memory_order_relaxed);
        m_Stats.WorkerIoBytes = m_AsyncState->WorkerIoBytes.load(std::memory_order_relaxed);
    }

    // 4. Enforce strict RAM & VRAM LRU budgets
    while ((m_Stats.CurrentRamBytes > m_Config.RamBudgetBytes ||
            m_Stats.CurrentVramBytes > m_Config.VramBudgetBytes) &&
           m_Stats.ResidentChunkCount > 0u) {
        std::uint32_t victimIdx = totalChunks;
        std::uint64_t oldestTick = std::numeric_limits<std::uint64_t>::max();
        double farthestSq = -1.0;
        for (std::uint32_t ci = 0u; ci < totalChunks; ++ci) {
            const auto& slot = m_Slots[ci];
            if (slot.State != ChunkResidencyState::Resident) continue;
            const double dSq = ComputeDistanceSqXZD(terrainOriginD, terrainXf, terrain, slot.ChunkX, slot.ChunkZ, observerPosD);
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
            observerPosF, m_Config.StreamInRadius, EffectiveStreamOutRadius());
    }
    SyncHlodVisibility(procGeo, owner, terrain);
}

void TerrainStreamPager::SyncHlodVisibility(const Kite::SDK::ProceduralGeometryService* procGeo,
                                            std::uint64_t owner,
                                            NativeTerrain& terrain) {
    if (!m_Initialized || !m_Config.Enabled) {
        m_Stats.ResidentHlodCount = 0u;
        return;
    }
    if (procGeo) {
        TerrainMeshBuilder::EnsureMaterialArrays(procGeo, owner, terrain);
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
