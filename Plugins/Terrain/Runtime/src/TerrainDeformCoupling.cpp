#include <KiteTerrain/TerrainDeformCoupling.hpp>
#include <KiteTerrain/NativeTerrain.hpp>
#include <KiteTerrain/TerrainWorldGrid.hpp>
#include "TerrainRuntimeInternal.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace KiteTerrain {

namespace {

inline float Saturate(float v) noexcept {
    return std::clamp(v, 0.0f, 1.0f);
}

inline float Smoothstep(float edge0, float edge1, float x) noexcept {
    const float t = Saturate((x - edge0) / std::max(edge1 - edge0, 1e-6f));
    return t * t * (3.0f - 2.0f * t);
}

inline float Lerp(float a, float b, float t) noexcept {
    return a + (b - a) * t;
}

float EvaluateSingleStampDeltaXZ(const Kite::SDK::TerrainDeformStampPOD& st,
                                 double worldX,
                                 double worldZ) noexcept {
    const double radius = std::max(static_cast<double>(st.RadiusMeters), 0.05);
    const auto kind = st.Kind;
    if (kind == Kite::SDK::TerrainDeformStampKindPOD::Crater) {
        const double dx = worldX - st.WorldPositionD[0];
        const double dz = worldZ - st.WorldPositionD[2];
        const float u = static_cast<float>(std::hypot(dx, dz) / radius);
        if (u >= 1.55f) return 0.0f;
        const float bowl = (u < 1.0f) ? std::pow(Saturate(1.0f - u * u), 1.35f) : 0.0f;
        const float rimT = (u - 1.04f) / 0.24f;
        const float rimWeight = std::exp(-rimT * rimT) *
                                Smoothstep(0.75f, 0.96f, u) *
                                (1.0f - Smoothstep(1.25f, 1.52f, u));
        return st.DepthDeltaMeters * bowl + st.RimHeightMeters * rimWeight;
    }

    if (kind == Kite::SDK::TerrainDeformStampKindPOD::WheelTrack ||
        kind == Kite::SDK::TerrainDeformStampKindPOD::MudSink) {
        const double ax = st.PrevWorldPositionD[0];
        const double az = st.PrevWorldPositionD[2];
        const double bx = st.WorldPositionD[0];
        const double bz = st.WorldPositionD[2];
        const double abx = bx - ax;
        const double abz = bz - az;
        const double abLen2 = abx * abx + abz * abz;
        const double t = (abLen2 > 1e-6)
            ? std::clamp(((worldX - ax) * abx + (worldZ - az) * abz) / abLen2, 0.0, 1.0)
            : 0.0;
        const double cx = ax + abx * t;
        const double cz = az + abz * t;
        const float u = static_cast<float>(std::hypot(worldX - cx, worldZ - cz) / radius);
        if (u >= 1.65f) return 0.0f;
        const float groove = (u < 1.0f)
            ? (std::cos(Saturate(u) * 1.57079632f) * Saturate(1.0f - u * u))
            : 0.0f;
        const float bermT = (u - 1.12f) / 0.22f;
        const float berm = std::exp(-bermT * bermT) *
                           Smoothstep(0.74f, 0.98f, u) *
                           (1.0f - Smoothstep(1.32f, 1.60f, u));
        return st.DepthDeltaMeters * groove + st.RimHeightMeters * berm;
    }

    const double dx = worldX - st.WorldPositionD[0];
    const double dz = worldZ - st.WorldPositionD[2];
    const float u = static_cast<float>(std::hypot(dx, dz) / radius);
    if (u >= 1.0f) return 0.0f;
    return st.DepthDeltaMeters * std::pow(Saturate(1.0f - u * u), 1.25f);
}

std::uint64_t HashCraterCorridorId(double x, double z, float radius) noexcept {
    const auto qx = static_cast<std::uint64_t>(static_cast<std::int64_t>(std::llround(x * 2.0)));
    const auto qz = static_cast<std::uint64_t>(static_cast<std::int64_t>(std::llround(z * 2.0)));
    const auto qr = static_cast<std::uint64_t>(static_cast<std::int64_t>(std::llround(radius * 4.0)));
    std::uint64_t h = 0x4D34390000000000ull ^ (qx * 0x9e3779b97f4a7c15ull);
    h ^= qz * 0xbf58476d1ce4e5b9ull;
    h ^= qr * 0x94d049bb133111ebull;
    return h | 1ull;
}

} // namespace

std::uint64_t TerrainDeformCouplingManager::CellKey(std::int32_t cx, std::int32_t cz) noexcept {
    return (static_cast<std::uint64_t>(static_cast<std::uint32_t>(cx)) << 32u) |
           static_cast<std::uint64_t>(static_cast<std::uint32_t>(cz));
}

void TerrainDeformCouplingManager::IndexPersistentStamp(
    TerrainDeformSceneBucket& bucket,
    std::uint64_t globalIdx,
    const Kite::SDK::TerrainDeformStampPOD& stamp) {
    const double pad = std::max(static_cast<double>(stamp.RadiusMeters), 0.05) * 1.7;
    const double minX = std::min(stamp.WorldPositionD[0], stamp.PrevWorldPositionD[0]) - pad;
    const double maxX = std::max(stamp.WorldPositionD[0], stamp.PrevWorldPositionD[0]) + pad;
    const double minZ = std::min(stamp.WorldPositionD[2], stamp.PrevWorldPositionD[2]) - pad;
    const double maxZ = std::max(stamp.WorldPositionD[2], stamp.PrevWorldPositionD[2]) + pad;

    const auto cMinX = static_cast<std::int32_t>(std::floor(minX / TerrainDeformSceneBucket::kSpatialCellMeters));
    const auto cMaxX = static_cast<std::int32_t>(std::floor(maxX / TerrainDeformSceneBucket::kSpatialCellMeters));
    const auto cMinZ = static_cast<std::int32_t>(std::floor(minZ / TerrainDeformSceneBucket::kSpatialCellMeters));
    const auto cMaxZ = static_cast<std::int32_t>(std::floor(maxZ / TerrainDeformSceneBucket::kSpatialCellMeters));
    for (std::int32_t cz = cMinZ; cz <= cMaxZ; ++cz) {
        for (std::int32_t cx = cMinX; cx <= cMaxX; ++cx) {
            bucket.SpatialCellToGlobalIndex[CellKey(cx, cz)].push_back(globalIdx);
        }
    }
}

void TerrainDeformCouplingManager::EnqueueStamp(
    const Kite::SDK::RuntimeServices*,
    const Kite::SDK::ProceduralGeometryService*,
    const Kite::SDK::PluginBusService* bus,
    std::uint64_t owner,
    std::uint64_t sceneId,
    NativeTerrain* terrain,
    TerrainWorldGrid* worldGrid,
    const Kite::SDK::TerrainDeformStampPOD& stamp,
    bool fromBusEvent) {
    if (sceneId == 0ull || !std::isfinite(stamp.RadiusMeters) || stamp.RadiusMeters <= 0.0f) {
        return;
    }

    auto& bucket = m_Scenes[sceneId];
    if (bucket.SuppressBusReentry && fromBusEvent) {
        return;
    }

    Kite::SDK::TerrainDeformStampPOD sanitized = stamp;
    sanitized.StructSize = sizeof(sanitized);
    sanitized.Version = Kite::SDK::Version;
    bucket.PendingFrameStamps.push_back(sanitized);
    bucket.DirtyGPUFlush = true;

    const bool persist = (sanitized.Flags & Kite::SDK::TerrainDeformFlagPersistDelta) != 0u;
    if (persist) {
        if (bucket.PersistentStamps.size() >= TerrainDeformSceneBucket::kMaxPersistentStamps) {
            bucket.PersistentStamps.pop_front();
            ++bucket.PersistentEpochOffset;
            // Rebuild spatial index lazily on ring rollover so stale indices are pruned cleanly.
            bucket.SpatialCellToGlobalIndex.clear();
            for (std::size_t i = 0; i < bucket.PersistentStamps.size(); ++i) {
                IndexPersistentStamp(bucket, bucket.PersistentEpochOffset + i, bucket.PersistentStamps[i]);
            }
        }
        const std::uint64_t gIdx = bucket.PersistentEpochOffset + bucket.PersistentStamps.size();
        bucket.PersistentStamps.push_back(sanitized);
        IndexPersistentStamp(bucket, gIdx, sanitized);
        (void)worldGrid;
    }

    // Coupling 1: M45 Foliage bend / blast flatten & deep crater exclusion corridor
    if ((sanitized.Flags & Kite::SDK::TerrainDeformFlagFlattenFoliage) != 0u) {
        DeformFoliageBendEntry bend{};
        bend.Stamp.StructSize = sizeof(bend.Stamp);
        bend.Stamp.Version = Kite::SDK::Version;
        bend.Stamp.Position[0] = static_cast<float>(sanitized.WorldPositionD[0]);
        bend.Stamp.Position[1] = static_cast<float>(sanitized.WorldPositionD[1]);
        bend.Stamp.Position[2] = static_cast<float>(sanitized.WorldPositionD[2]);
        bend.Stamp.Radius = std::max(0.5f, sanitized.RadiusMeters * 1.35f);
        bend.Stamp.Velocity[0] = static_cast<float>(sanitized.WorldPositionD[0] - sanitized.PrevWorldPositionD[0]) * 12.0f;
        bend.Stamp.Velocity[1] = -2.0f;
        bend.Stamp.Velocity[2] = static_cast<float>(sanitized.WorldPositionD[2] - sanitized.PrevWorldPositionD[2]) * 12.0f;
        bend.Stamp.Strength = (sanitized.Kind == Kite::SDK::TerrainDeformStampKindPOD::Crater) ? 4.0f : 2.5f;
        bend.RemainingFrames = 2u;
        if (bucket.ActiveFoliageBends.size() < 256u) {
            bucket.ActiveFoliageBends.push_back(bend);
        }
        ++bucket.CoupledFoliageBendCount;

        if (!fromBusEvent && bus && bus->PublishPluginEvent && owner != 0ull &&
            sanitized.Kind == Kite::SDK::TerrainDeformStampKindPOD::Crater &&
            sanitized.DepthDeltaMeters <= -0.35f) {
            const std::uint64_t corId = HashCraterCorridorId(
                sanitized.WorldPositionD[0], sanitized.WorldPositionD[2], sanitized.RadiusMeters);
            if (bucket.EmittedCraterCorridors.insert(corId).second) {
                Kite::SDK::Contracts::FoliageExclusionCorridorV1 cor{};
                cor.StructSize = sizeof(cor);
                cor.Version = Kite::SDK::Version;
                cor.SceneId = sceneId;
                cor.SourceEntityId = corId;
                cor.HalfWidthMeters = sanitized.RadiusMeters * 0.95f;
                cor.VerticalClearanceMeters = std::max(2.0f, std::abs(sanitized.DepthDeltaMeters) + 2.0f);
                cor.BoundsMin[0] = static_cast<float>(sanitized.WorldPositionD[0]) - cor.HalfWidthMeters;
                cor.BoundsMin[1] = static_cast<float>(sanitized.WorldPositionD[1]) - std::abs(sanitized.DepthDeltaMeters) - 1.0f;
                cor.BoundsMin[2] = static_cast<float>(sanitized.WorldPositionD[2]) - cor.HalfWidthMeters;
                cor.BoundsMax[0] = static_cast<float>(sanitized.WorldPositionD[0]) + cor.HalfWidthMeters;
                cor.BoundsMax[1] = static_cast<float>(sanitized.WorldPositionD[1]) + std::max(1.0f, sanitized.RimHeightMeters) + 2.0f;
                cor.BoundsMax[2] = static_cast<float>(sanitized.WorldPositionD[2]) + cor.HalfWidthMeters;
                (void)bus->PublishPluginEvent(
                    bus->User, owner, sceneId,
                    Kite::SDK::Contracts::kFoliageExclusionCorridorTopic, &cor, sizeof(cor));
            }
        }
    }

    // Coupling 2: M48 Water splash/ripple when crater/wheel interacts with shoreline or water table
    if (bus && bus->QueryPluginInterface && owner != 0ull) {
        const auto* waterApi = static_cast<const Kite::SDK::Contracts::WaterSurfaceInterfaceV1*>(
            bus->QueryPluginInterface(
                bus->User, owner, Kite::SDK::Contracts::kWaterSurfaceInterfaceV1,
                sizeof(Kite::SDK::Contracts::WaterSurfaceInterfaceV1)));
        if (waterApi && waterApi->SampleWaterSurface) {
            Kite::SDK::Contracts::WaterSurfaceSampleV1 ws{};
            ws.StructSize = sizeof(ws);
            ws.Version = Kite::SDK::Version;
            if (waterApi->SampleWaterSurface(waterApi->User, sceneId, sanitized.WorldPositionD[0], sanitized.WorldPositionD[2], &ws) &&
                ws.Found != 0u) {
                const double lowestGroundY = sanitized.WorldPositionD[1] + static_cast<double>(sanitized.DepthDeltaMeters);
                const double highestSplashY = sanitized.WorldPositionD[1] + static_cast<double>(sanitized.RadiusMeters);
                if (lowestGroundY <= ws.SurfaceHeightD + 0.5 &&
                    highestSplashY >= ws.SurfaceHeightD - static_cast<double>(std::max(ws.WaterDepth, 2.0f))) {
                    Kite::SDK::WaterWakeStampPOD wake{};
                    wake.StructSize = sizeof(wake);
                    wake.Version = Kite::SDK::Version;
                    wake.WorldPositionD[0] = sanitized.WorldPositionD[0];
                    wake.WorldPositionD[1] = ws.SurfaceHeightD;
                    wake.WorldPositionD[2] = sanitized.WorldPositionD[2];
                    wake.RadiusMeters = std::max(0.6f, sanitized.RadiusMeters * 1.4f);
                    wake.VelocityXZ[0] = static_cast<float>(sanitized.WorldPositionD[0] - sanitized.PrevWorldPositionD[0]);
                    wake.VelocityXZ[1] = static_cast<float>(sanitized.WorldPositionD[2] - sanitized.PrevWorldPositionD[2]);
                    wake.Strength = std::clamp(std::abs(sanitized.DepthDeltaMeters) * 2.2f + 0.6f, 0.35f, 6.0f);
                    wake.TurbidityDeposit = std::clamp(sanitized.ScorchOrMudFactor, 0.25f, 1.0f);
                    wake.Flags = 1u;
                    if (bucket.PendingWaterWakes.size() < 64u) {
                        bucket.PendingWaterWakes.push_back(wake);
                    }
                    ++bucket.CoupledWaterWakeCount;
                }
            }
        }
    }

    // Coupling 3: Publish world.terrain.deform PluginBus event to Water / Foliage / listeners
    if (!fromBusEvent && bus && bus->PublishPluginEvent && owner != 0ull) {
        Kite::SDK::Contracts::TerrainDeformEventV1 evt{};
        evt.StructSize = sizeof(evt);
        evt.Version = Kite::SDK::Version;
        evt.SceneId = sceneId;
        std::memcpy(evt.WorldPositionD, sanitized.WorldPositionD, sizeof(evt.WorldPositionD));
        std::memcpy(evt.PrevWorldPositionD, sanitized.PrevWorldPositionD, sizeof(evt.PrevWorldPositionD));
        evt.RadiusMeters = sanitized.RadiusMeters;
        evt.DepthDeltaMeters = sanitized.DepthDeltaMeters;
        evt.RimHeightMeters = sanitized.RimHeightMeters;
        evt.ScorchOrMudFactor = sanitized.ScorchOrMudFactor;
        evt.Kind = static_cast<std::uint32_t>(sanitized.Kind);
        evt.Flags = sanitized.Flags;
        bucket.SuppressBusReentry = true;
        (void)bus->PublishPluginEvent(
            bus->User, owner, sceneId,
            Kite::SDK::Contracts::kTerrainDeformEventTopic, &evt, sizeof(evt));
        bucket.SuppressBusReentry = false;
        ++bucket.CoupledBusEventCount;
    }

    // Coupling 4: Threshold-gated collision dirty sub-rect bucketing (M49-C2)
    bucket.BoundTerrain = terrain;
    bucket.BoundWorldGrid = worldGrid;
    if ((sanitized.Flags & Kite::SDK::TerrainDeformFlagAffectsPhysics) != 0u) {
        const float threshold = (terrain && terrain->ClipmapConfig.CollisionDeformThreshold > 0.0f)
            ? terrain->ClipmapConfig.CollisionDeformThreshold
            : 0.15f;
        const float peakMag = std::max(std::abs(sanitized.DepthDeltaMeters), std::abs(sanitized.RimHeightMeters));
        if (peakMag < threshold) {
            ++bucket.PhysicsPatchesSkippedThreshold;
        } else if (terrain && terrain->Running && !terrain->Chunks.empty() && terrain->Spacing > 1e-4f) {
            Kite::SDK::Transform xf{};
            xf.Rotation[0] = 1.0f;
            xf.Scale[0] = xf.Scale[1] = xf.Scale[2] = 1.0f;
            const auto& rt = detail::RuntimeState();
            const auto* srv = rt.Services;
            if (srv && srv->GetTransform && terrain->EntityId != 0u) {
                (void)srv->GetTransform(srv->User, owner, { sceneId, terrain->EntityId }, &xf);
            }
            const double invSpX = 1.0 / std::max(1e-4, static_cast<double>(terrain->Spacing) * xf.Scale[0]);
            const double invSpZ = 1.0 / std::max(1e-4, static_cast<double>(terrain->Spacing) * xf.Scale[2]);
            const double pad = std::max(static_cast<double>(sanitized.RadiusMeters), 0.05) * 1.65;
            const double minWX = std::min(sanitized.WorldPositionD[0], sanitized.PrevWorldPositionD[0]) - pad;
            const double maxWX = std::max(sanitized.WorldPositionD[0], sanitized.PrevWorldPositionD[0]) + pad;
            const double minWZ = std::min(sanitized.WorldPositionD[2], sanitized.PrevWorldPositionD[2]) - pad;
            const double maxWZ = std::max(sanitized.WorldPositionD[2], sanitized.PrevWorldPositionD[2]) + pad;

            const auto gMinX = static_cast<std::int64_t>(std::floor((minWX - xf.Position[0]) * invSpX));
            const auto gMaxX = static_cast<std::int64_t>(std::ceil((maxWX - xf.Position[0]) * invSpX));
            const auto gMinZ = static_cast<std::int64_t>(std::floor((minWZ - xf.Position[2]) * invSpZ));
            const auto gMaxZ = static_cast<std::int64_t>(std::ceil((maxWZ - xf.Position[2]) * invSpZ));

            const std::uint32_t step = (terrain->ChunkSize > 1u) ? (terrain->ChunkSize - 1u) : 1u;
            const std::uint32_t cxCount = terrain->ChunksX();
            const std::uint32_t czCount = terrain->ChunksZ();
            const std::int64_t maxVertX = static_cast<std::int64_t>(terrain->Width > 0u ? terrain->Width - 1u : 0u);
            const std::int64_t maxVertZ = static_cast<std::int64_t>(terrain->Depth > 0u ? terrain->Depth - 1u : 0u);
            if (gMaxX >= 0 && gMaxZ >= 0 && gMinX <= maxVertX && gMinZ <= maxVertZ && cxCount > 0u && czCount > 0u) {
                const std::uint32_t clX0 = static_cast<std::uint32_t>(std::max<std::int64_t>(0, gMinX));
                const std::uint32_t clX1 = static_cast<std::uint32_t>(std::min<std::int64_t>(maxVertX, gMaxX));
                const std::uint32_t clZ0 = static_cast<std::uint32_t>(std::max<std::int64_t>(0, gMinZ));
                const std::uint32_t clZ1 = static_cast<std::uint32_t>(std::min<std::int64_t>(maxVertZ, gMaxZ));
                const std::uint32_t cx0 = std::min(clX0 / step, cxCount - 1u);
                const std::uint32_t cx1 = std::min(clX1 / step, cxCount - 1u);
                const std::uint32_t cz0 = std::min(clZ0 / step, czCount - 1u);
                const std::uint32_t cz1 = std::min(clZ1 / step, czCount - 1u);

                for (std::uint32_t cz = cz0; cz <= cz1; ++cz) {
                    const std::uint32_t cStartZ = cz * step;
                    const std::uint32_t cEndZ = std::min(cStartZ + step, terrain->Depth - 1u);
                    const std::uint32_t nz = (cEndZ >= cStartZ) ? (cEndZ - cStartZ + 1u) : 0u;
                    for (std::uint32_t cx = cx0; cx <= cx1; ++cx) {
                        const std::uint32_t cStartX = cx * step;
                        const std::uint32_t cEndX = std::min(cStartX + step, terrain->Width - 1u);
                        const std::uint32_t nx = (cEndX >= cStartX) ? (cEndX - cStartX + 1u) : 0u;
                        const std::uint32_t chunkIdx = cz * cxCount + cx;
                        if (chunkIdx >= terrain->Chunks.size() || terrain->Chunks[chunkIdx].PhysicsBodyId == 0u ||
                            nx < 2u || nz < 2u) {
                            continue;
                        }
                        const std::uint32_t lMinX = (clX0 > cStartX) ? (clX0 - cStartX) : 0u;
                        const std::uint32_t lMaxX = std::min(nx - 1u, (clX1 > cStartX) ? (clX1 - cStartX) : 0u);
                        const std::uint32_t lMinZ = (clZ0 > cStartZ) ? (clZ0 - cStartZ) : 0u;
                        const std::uint32_t lMaxZ = std::min(nz - 1u, (clZ1 > cStartZ) ? (clZ1 - cStartZ) : 0u);
                        if (lMaxX < lMinX || lMaxZ < lMinZ) continue;
                        const std::uint32_t lSizeX = (lMaxX - lMinX) + 1u;
                        const std::uint32_t lSizeZ = (lMaxZ - lMinZ) + 1u;

                        if (const auto pIt = bucket.PendingPatchIndexByChunk.find(chunkIdx);
                            pIt != bucket.PendingPatchIndexByChunk.end() &&
                            pIt->second < bucket.PendingPhysicsPatches.size()) {
                            auto& ex = bucket.PendingPhysicsPatches[pIt->second];
                            const std::uint32_t uMinX = std::min(ex.StartLocalX, lMinX);
                            const std::uint32_t uMinZ = std::min(ex.StartLocalZ, lMinZ);
                            const std::uint32_t uEndX = std::max(ex.StartLocalX + ex.SizeLocalX, lMinX + lSizeX);
                            const std::uint32_t uEndZ = std::max(ex.StartLocalZ + ex.SizeLocalZ, lMinZ + lSizeZ);
                            ex.StartLocalX = uMinX;
                            ex.StartLocalZ = uMinZ;
                            ex.SizeLocalX = uEndX - uMinX;
                            ex.SizeLocalZ = uEndZ - uMinZ;
                        } else {
                            TerrainChunkPatchRect rect{};
                            rect.ChunkIndex = chunkIdx;
                            rect.StartLocalX = lMinX;
                            rect.StartLocalZ = lMinZ;
                            rect.SizeLocalX = lSizeX;
                            rect.SizeLocalZ = lSizeZ;
                            bucket.PendingPatchIndexByChunk[chunkIdx] = bucket.PendingPhysicsPatches.size();
                            bucket.PendingPhysicsPatches.push_back(rect);
                            ++bucket.PhysicsPatchesQueued;
                        }
                    }
                }
            }
        }
    }
}

void TerrainDeformCouplingManager::FlushSceneFrame(
    const Kite::SDK::ProceduralGeometryService* procGeo,
    std::uint64_t owner,
    std::uint64_t sceneId,
    const double observerAbsXZ[2],
    float deformGridSpanMeters) {
    auto it = m_Scenes.find(sceneId);
    if (it == m_Scenes.end() || !procGeo || owner == 0ull || sceneId == 0ull) {
        return;
    }
    auto& bucket = it->second;

    if (procGeo->PushTerrainDeformStamps && bucket.DirtyGPUFlush) {
        std::vector<Kite::SDK::TerrainDeformStampPOD> combined;
        const double halfReach = std::max(64.0, static_cast<double>(deformGridSpanMeters) * 0.90);
        combined.reserve(bucket.PendingFrameStamps.size() + 64u);
        for (const auto& s : bucket.PendingFrameStamps) {
            combined.push_back(s);
        }
        if (observerAbsXZ) {
            for (const auto& ps : bucket.PersistentStamps) {
                if (std::abs(ps.WorldPositionD[0] - observerAbsXZ[0]) <= halfReach &&
                    std::abs(ps.WorldPositionD[2] - observerAbsXZ[1]) <= halfReach) {
                    combined.push_back(ps);
                }
            }
        }
        (void)procGeo->PushTerrainDeformStamps(
            procGeo->User, owner, sceneId,
            combined.empty() ? nullptr : combined.data(),
            static_cast<std::uint32_t>(combined.size()));
        bucket.PendingFrameStamps.clear();
        bucket.DirtyGPUFlush = false;
    }

    if (procGeo->SetFoliageInteractionStamps) {
        if (!bucket.ActiveFoliageBends.empty()) {
            std::vector<Kite::SDK::FoliageBendStampPOD> bends;
            bends.reserve(bucket.ActiveFoliageBends.size());
            for (auto& e : bucket.ActiveFoliageBends) {
                bends.push_back(e.Stamp);
                if (e.RemainingFrames > 0u) --e.RemainingFrames;
            }
            (void)procGeo->SetFoliageInteractionStamps(
                procGeo->User, owner, sceneId, bends.data(), static_cast<std::uint32_t>(bends.size()));
            std::erase_if(bucket.ActiveFoliageBends, [](const DeformFoliageBendEntry& e) {
                return e.RemainingFrames == 0u;
            });
            bucket.HadFoliageBendsLastFlush = true;
        } else if (bucket.HadFoliageBendsLastFlush) {
            (void)procGeo->SetFoliageInteractionStamps(procGeo->User, owner, sceneId, nullptr, 0u);
            bucket.HadFoliageBendsLastFlush = false;
        }
    }

    if (procGeo->SetWaterWakeStamps) {
        if (!bucket.PendingWaterWakes.empty()) {
            (void)procGeo->SetWaterWakeStamps(
                procGeo->User, owner, sceneId,
                bucket.PendingWaterWakes.data(),
                static_cast<std::uint32_t>(bucket.PendingWaterWakes.size()));
            bucket.PendingWaterWakes.clear();
            bucket.HadWaterWakesLastFlush = true;
        } else if (bucket.HadWaterWakesLastFlush) {
            (void)procGeo->SetWaterWakeStamps(procGeo->User, owner, sceneId, nullptr, 0u);
            bucket.HadWaterWakesLastFlush = false;
        }
    }

    const auto& rt = detail::RuntimeState();
    FlushPhysicsPatches(rt.Services, rt.PhysicsService, owner, sceneId, 0u, false);
}

void TerrainDeformCouplingManager::FlushPhysicsPatches(
    const Kite::SDK::RuntimeServices* services,
    const Kite::SDK::PhysicsService* physics,
    std::uint64_t owner,
    std::uint64_t sceneId,
    std::uint32_t maxPatchesOverride,
    bool waitForAsync) {
    auto it = m_Scenes.find(sceneId);
    if (it == m_Scenes.end() || !physics || owner == 0ull || sceneId == 0ull) {
        return;
    }
    auto& bucket = it->second;
    if (physics->StructSize >= sizeof(Kite::SDK::PhysicsService) && physics->PumpAsyncHeightFieldPatches) {
        (void)physics->PumpAsyncHeightFieldPatches(physics->User, owner, sceneId, 0u, false, nullptr, nullptr);
    }

    if (bucket.BoundTerrain && bucket.BoundTerrain->Running && !bucket.PendingPhysicsPatches.empty()) {
        const std::uint32_t defaultBudget = std::max(1u, bucket.BoundTerrain->ClipmapConfig.MaxPhysicsPatchesPerStep);
        const std::uint32_t budget = (maxPatchesOverride > 0u) ? maxPatchesOverride : defaultBudget;
        const std::size_t popCount = std::min<std::size_t>(budget, bucket.PendingPhysicsPatches.size());
        auto sampleFn = [](void* user, std::uint64_t sId, double wx, double wz) noexcept -> float {
            return static_cast<const TerrainDeformCouplingManager*>(user)->SampleDeformDeltaAtD(sId, wx, wz);
        };
        for (std::size_t i = 0u; i < popCount; ++i) {
            const auto rect = bucket.PendingPhysicsPatches[i];
            if (TerrainPhysics::PatchChunkSubRectAsync(
                    services, physics, owner, *bucket.BoundTerrain, bucket.BoundWorldGrid,
                    rect, sampleFn, this)) {
                ++bucket.PhysicsPatchesDispatched;
            }
        }
        bucket.PendingPhysicsPatches.erase(
            bucket.PendingPhysicsPatches.begin(),
            bucket.PendingPhysicsPatches.begin() + static_cast<std::ptrdiff_t>(popCount));
        bucket.PendingPatchIndexByChunk.clear();
        for (std::size_t i = 0u; i < bucket.PendingPhysicsPatches.size(); ++i) {
            bucket.PendingPatchIndexByChunk[bucket.PendingPhysicsPatches[i].ChunkIndex] = i;
        }
    }

    if (waitForAsync && physics->StructSize >= sizeof(Kite::SDK::PhysicsService) &&
        physics->PumpAsyncHeightFieldPatches) {
        (void)physics->PumpAsyncHeightFieldPatches(physics->User, owner, sceneId, 0u, true, nullptr, nullptr);
    }
}

void TerrainDeformCouplingManager::ClearScene(
    const Kite::SDK::ProceduralGeometryService* procGeo,
    std::uint64_t owner,
    std::uint64_t sceneId) {
    const auto it = m_Scenes.find(sceneId);
    NativeTerrain* boundTerrain = (it != m_Scenes.end()) ? it->second.BoundTerrain : nullptr;
    const bool hadPhysicsPatches = (it != m_Scenes.end() && it->second.PhysicsPatchesDispatched > 0ull);
    m_Scenes.erase(sceneId);
    if (hadPhysicsPatches && boundTerrain && boundTerrain->Running) {
        const auto& rt = detail::RuntimeState();
        TerrainPhysics::SyncChunkPhysicsBodies(rt.Services, rt.PhysicsService, owner, *boundTerrain, true);
    }
    if (procGeo && owner != 0ull && sceneId != 0ull) {
        if (procGeo->PushTerrainDeformStamps) {
            (void)procGeo->PushTerrainDeformStamps(procGeo->User, owner, sceneId, nullptr, 0u);
        }
        if (procGeo->SetFoliageInteractionStamps) {
            (void)procGeo->SetFoliageInteractionStamps(procGeo->User, owner, sceneId, nullptr, 0u);
        }
        if (procGeo->SetWaterWakeStamps) {
            (void)procGeo->SetWaterWakeStamps(procGeo->User, owner, sceneId, nullptr, 0u);
        }
    }
}

void TerrainDeformCouplingManager::ClearAll() {
    m_Scenes.clear();
}

float TerrainDeformCouplingManager::SampleDeformDeltaAtD(
    std::uint64_t sceneId,
    double worldX,
    double worldZ) const noexcept {
    const auto sIt = m_Scenes.find(sceneId);
    if (sIt == m_Scenes.end() || sIt->second.PersistentStamps.empty()) {
        return 0.0f;
    }
    const auto& bucket = sIt->second;
    const auto cx = static_cast<std::int32_t>(std::floor(worldX / TerrainDeformSceneBucket::kSpatialCellMeters));
    const auto cz = static_cast<std::int32_t>(std::floor(worldZ / TerrainDeformSceneBucket::kSpatialCellMeters));
    const auto cIt = bucket.SpatialCellToGlobalIndex.find(CellKey(cx, cz));
    if (cIt == bucket.SpatialCellToGlobalIndex.end()) {
        return 0.0f;
    }

    float delta = 0.0f;
    for (const std::uint64_t gIdx : cIt->second) {
        if (gIdx < bucket.PersistentEpochOffset) continue;
        const std::size_t localIdx = static_cast<std::size_t>(gIdx - bucket.PersistentEpochOffset);
        if (localIdx >= bucket.PersistentStamps.size()) continue;
        const auto& st = bucket.PersistentStamps[localIdx];
        if (st.Kind == Kite::SDK::TerrainDeformStampKindPOD::WheelTrack ||
            st.Kind == Kite::SDK::TerrainDeformStampKindPOD::MudSink) {
            const float d = EvaluateSingleStampDeltaXZ(st, worldX, worldZ);
            if (d < 0.0f) delta = std::min(delta, d);
            else if (delta > -0.04f) delta = std::max(delta, d);
        } else if (st.Kind == Kite::SDK::TerrainDeformStampKindPOD::Flatten) {
            const float d = EvaluateSingleStampDeltaXZ(st, worldX, worldZ);
            const double dx = worldX - st.WorldPositionD[0];
            const double dz = worldZ - st.WorldPositionD[2];
            const float u = static_cast<float>(std::hypot(dx, dz) / std::max(static_cast<double>(st.RadiusMeters), 0.05));
            if (u < 1.0f) {
                delta = Lerp(delta, st.DepthDeltaMeters, std::pow(Saturate(1.0f - u * u), 1.25f));
            }
            (void)d;
        } else {
            const float raw = EvaluateSingleStampDeltaXZ(st, worldX, worldZ);
            const float headRoom = Saturate(1.0f - std::abs(delta) / 24.0f);
            delta += raw * Lerp(0.35f, 1.0f, headRoom);
        }
    }
    return std::clamp(delta, -24.0f, 8.0f);
}

void TerrainDeformCouplingManager::GetStats(
    std::uint64_t sceneId,
    std::uint32_t* outPersistentCount,
    std::uint32_t* outPendingCount,
    std::uint32_t* outCoupledFoliageCount,
    std::uint32_t* outCoupledWaterCount) const noexcept {
    const auto sIt = m_Scenes.find(sceneId);
    if (sIt == m_Scenes.end()) {
        if (outPersistentCount) *outPersistentCount = 0u;
        if (outPendingCount) *outPendingCount = 0u;
        if (outCoupledFoliageCount) *outCoupledFoliageCount = 0u;
        if (outCoupledWaterCount) *outCoupledWaterCount = 0u;
        return;
    }
    const auto& b = sIt->second;
    if (outPersistentCount) *outPersistentCount = static_cast<std::uint32_t>(b.PersistentStamps.size());
    if (outPendingCount) *outPendingCount = static_cast<std::uint32_t>(b.PendingFrameStamps.size());
    if (outCoupledFoliageCount) *outCoupledFoliageCount = b.CoupledFoliageBendCount;
    if (outCoupledWaterCount) *outCoupledWaterCount = b.CoupledWaterWakeCount;
}

void TerrainDeformCouplingManager::GetPhysicsDeformStats(
    const Kite::SDK::PhysicsService* physics,
    std::uint64_t owner,
    std::uint64_t sceneId,
    std::uint64_t* outQueued,
    std::uint64_t* outDispatched,
    std::uint64_t* outSkippedThreshold,
    std::uint32_t* outPendingQueue,
    std::uint32_t* outInFlightAsync) const noexcept {
    std::uint32_t inFlight = 0u;
    if (physics && owner != 0ull && sceneId != 0ull &&
        physics->StructSize >= sizeof(Kite::SDK::PhysicsService) && physics->PumpAsyncHeightFieldPatches) {
        std::uint32_t applied = 0u;
        (void)const_cast<Kite::SDK::PhysicsService*>(physics)->PumpAsyncHeightFieldPatches(
            physics->User, owner, sceneId, 0xFFFFFFFFu, false, &applied, &inFlight);
    }
    if (outInFlightAsync) *outInFlightAsync = inFlight;

    const auto sIt = m_Scenes.find(sceneId);
    if (sIt == m_Scenes.end()) {
        if (outQueued) *outQueued = 0ull;
        if (outDispatched) *outDispatched = 0ull;
        if (outSkippedThreshold) *outSkippedThreshold = 0ull;
        if (outPendingQueue) *outPendingQueue = 0u;
        return;
    }
    const auto& b = sIt->second;
    if (outQueued) *outQueued = b.PhysicsPatchesQueued;
    if (outDispatched) *outDispatched = b.PhysicsPatchesDispatched;
    if (outSkippedThreshold) *outSkippedThreshold = b.PhysicsPatchesSkippedThreshold;
    if (outPendingQueue) *outPendingQueue = static_cast<std::uint32_t>(b.PendingPhysicsPatches.size());
}

} // namespace KiteTerrain
