#include <Kite/PluginSDK.hpp>
#include <Kite/Contracts/WorldPluginContracts.hpp>
#include <KiteFoliage/FoliageCellManager.hpp>
#include <KiteFoliage/FoliageContainer.hpp>
#include <KiteFoliage/FoliagePhysicsPool.hpp>
#include <KiteFoliage/FoliageProceduralGrass.hpp>
#include <KiteFoliage/FoliageScatterEngine.hpp>
#include <KiteFoliage/NativeFoliage.hpp>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace {

using Data = KiteFoliage::NativeFoliageVolume;

const Kite::SDK::RuntimeServices* services = nullptr;
const Kite::SDK::ProceduralGeometryService* procGeoService = nullptr;
const Kite::SDK::PhysicsService* physicsService = nullptr;
const Kite::SDK::NavigationService* navService = nullptr;
const Kite::SDK::AssetIOService* assetIOService = nullptr;
const Kite::SDK::WorldQueryService* worldQueryService = nullptr;
const Kite::SDK::PluginBusService* busService = nullptr;
const Kite::SDK::SimulationScaleService* simScaleService = nullptr;
std::uint64_t g_Owner = 0ull;
std::uint64_t g_TerrainModSubId = 0ull;
std::uint64_t g_SplineModSubId = 0ull;
std::uint64_t g_ExclusionCorridorSubId = 0ull;
std::uint64_t g_RebakeImpostorSubId = 0ull;
std::uint64_t g_TerrainDeformSubId = 0ull;

std::mutex g_CorridorsMutex;
std::unordered_map<std::uint64_t, std::unordered_map<std::uint64_t, Kite::SDK::Contracts::FoliageExclusionCorridorV1>> g_SceneExclusionCorridors;

std::mutex g_VolumesMutex;
std::vector<Data*> g_TrackedVolumes;
std::atomic<std::uint32_t> g_SubmittedAsyncJobs{0u};
std::atomic<std::uint32_t> g_CompletedAsyncJobs{0u};
std::atomic<std::uint32_t> g_PendingStreamingJobs{0u};
constexpr std::uint64_t kFoliageNavProviderId = 0x464F4C4E41563031ull;
constexpr std::uint64_t kFoliageInteractProviderId = 0x464F4C46454C4C31ull;

void ExtractYawQuatFromRows(const Kite::SDK::FoliageInstancePOD& pod, float outWxyz[4]) noexcept {
    // Normalize columns 0 and 2 yaw estimate around +Y
    const float sx = std::sqrt(pod.TransformRow0[0] * pod.TransformRow0[0] +
                               pod.TransformRow1[0] * pod.TransformRow1[0] +
                               pod.TransformRow2[0] * pod.TransformRow2[0]);
    const float c = (sx > 1e-5f) ? (pod.TransformRow0[0] / sx) : 1.0f;
    const float s = (sx > 1e-5f) ? (pod.TransformRow2[0] / sx) : 0.0f;
    const float halfYaw = 0.5f * std::atan2(s, c);
    outWxyz[0] = std::cos(halfYaw);
    outWxyz[1] = 0.0f;
    outWxyz[2] = std::sin(halfYaw);
    outWxyz[3] = 0.0f;
}

bool OnFellFoliageInstance(void*,
                           std::uint64_t sceneId,
                           const float* worldPos3,
                           float searchRadius,
                           Kite::SDK::WorldFoliageFellResultPOD* outResult) {
    if (!worldPos3 || !outResult || !(searchRadius > 0.0f)) return false;
    std::lock_guard<std::mutex> lock(g_VolumesMutex);

    Data* bestVol = nullptr;
    KiteFoliage::FoliageSpatialCell* bestCell = nullptr;
    KiteFoliage::FoliageCellSpeciesGroup* bestGroup = nullptr;
    const KiteFoliage::FoliageSpeciesRuntimeDesc* bestDesc = nullptr;
    std::uint32_t bestIdx = 0u;
    float bestDistSq = searchRadius * searchRadius;

    for (Data* d : g_TrackedVolumes) {
        if (!d || d->SceneId != sceneId || !d->Visible) continue;
        for (auto& cell : d->Cells) {
            if (!cell.Resident && d->EnableStreaming) continue;
            for (auto& g : cell.Species) {
                const KiteFoliage::FoliageSpeciesRuntimeDesc* spDesc = nullptr;
                for (const auto& s : d->SpeciesPalette) {
                    if (s.SpeciesId == g.SpeciesId) {
                        spDesc = &s;
                        break;
                    }
                }
                if (!spDesc || !spDesc->Destructible) continue;

                for (std::uint32_t i = 0u; i < static_cast<std::uint32_t>(g.Instances.size()); ++i) {
                    const auto& inst = g.Instances[i];
                    if ((inst.DensityAndMaskFlags & 1u) == 0u) continue;
                    if (!g.VisibilityBitmask.empty()) {
                        const std::size_t w = i / 64u;
                        const std::size_t b = i % 64u;
                        if (w < g.VisibilityBitmask.size() && ((g.VisibilityBitmask[w] >> b) & 1ull) == 0ull) {
                            continue;
                        }
                    }
                    const float dx = inst.TransformRow0[3] - worldPos3[0];
                    const float dy = inst.TransformRow1[3] - worldPos3[1];
                    const float dz = inst.TransformRow2[3] - worldPos3[2];
                    const float dSq = dx * dx + dy * dy + dz * dz;
                    if (dSq <= bestDistSq) {
                        bestDistSq = dSq;
                        bestVol = d;
                        bestCell = &cell;
                        bestGroup = &g;
                        bestDesc = spDesc;
                        bestIdx = i;
                    }
                }
            }
        }
    }

    if (!bestVol || !bestCell || !bestGroup || !bestDesc) return false;

    const std::size_t reqWords = (bestGroup->Instances.size() + 63u) / 64u;
    if (bestGroup->VisibilityBitmask.size() < reqWords) {
        bestGroup->VisibilityBitmask.resize(reqWords, ~0ull);
    }
    bestGroup->VisibilityBitmask[bestIdx / 64u] &= ~(1ull << (bestIdx % 64u));
    auto& inst = bestGroup->Instances[bestIdx];
    const bool isManual = (inst.DensityAndMaskFlags & KiteFoliage::kFoliageInstanceFlagManual) != 0u;
    inst.DensityAndMaskFlags &= ~KiteFoliage::kFoliageInstanceFlagActive;
    inst.DensityAndMaskFlags |= KiteFoliage::kFoliageInstanceFlagFelled;
    if (auto* ov = KiteFoliage::FoliageContainer::FindOrCreateOverride(
            bestVol->Overrides, bestCell->CellX, bestCell->CellZ, true)) {
        if (isManual) {
            bool updated = false;
            for (auto& man : ov->ManualAdditions) {
                if (man.SpeciesId == bestGroup->SpeciesId &&
                    man.Instance.Seed == inst.Seed &&
                    std::fabs(man.Instance.TransformRow0[3] - inst.TransformRow0[3]) < 1e-3f &&
                    std::fabs(man.Instance.TransformRow2[3] - inst.TransformRow2[3]) < 1e-3f) {
                    man.Instance = inst;
                    man.Felled = true;
                    updated = true;
                    break;
                }
            }
            if (!updated) {
                ov->ManualAdditions.push_back({bestGroup->SpeciesId, inst, true});
            }
        } else {
            const KiteFoliage::FoliageSuppressedKey key{bestGroup->SpeciesId, inst.Seed};
            if (std::find(ov->SuppressedKeys.begin(), ov->SuppressedKeys.end(), key) == ov->SuppressedKeys.end()) {
                ov->SuppressedKeys.push_back(key);
            }
        }
    }
    bestVol->ContentRevision += 1ull;

    if (procGeoService && procGeoService->UpdateInstancedMask && g_Owner != 0ull && bestGroup->BatchId != 0ull) {
        procGeoService->UpdateInstancedMask(
            procGeoService->User, g_Owner, bestVol->SceneId, bestGroup->BatchId,
            bestGroup->VisibilityBitmask.data(), static_cast<std::uint32_t>(bestGroup->VisibilityBitmask.size()));
    }

    bestVol->PhysicsPool.ReleaseInstanceCollider(
        bestCell->CellX, bestCell->CellZ, bestGroup->SpeciesId, bestIdx, physicsService, g_Owner, bestVol->SceneId);

    if (bestDesc->EnableNavObstacle && navService && navService->InvalidateWalkableBounds && g_Owner != 0ull) {
        const float r = std::max(1.0f, bestDesc->TrunkColliderRadius * 2.0f);
        const float bMin[3]{ inst.TransformRow0[3] - r, inst.TransformRow1[3] - 1.0f, inst.TransformRow2[3] - r };
        const float bMax[3]{ inst.TransformRow0[3] + r, inst.TransformRow1[3] + bestDesc->TrunkColliderHeight + 1.0f, inst.TransformRow2[3] + r };
        navService->InvalidateWalkableBounds(navService->User, g_Owner, bestVol->SceneId, bMin, bMax);
    }

    outResult->Felled = 1u;
    outResult->HasSpawnedEntity = 0u;
    outResult->MissingPrefabWarning = bestDesc->DynamicFellingPrefabPath.empty() ? 1u : 0u;
    outResult->WorldPosition[0] = inst.TransformRow0[3];
    outResult->WorldPosition[1] = inst.TransformRow1[3];
    outResult->WorldPosition[2] = inst.TransformRow2[3];
    ExtractYawQuatFromRows(inst, outResult->WorldRotationWxyz);
    outResult->Scale = inst.ScaleBias;
    outResult->CellX = bestCell->CellX;
    outResult->CellZ = bestCell->CellZ;
    outResult->InstanceIndex = bestIdx;
    std::snprintf(outResult->SpeciesId, sizeof(outResult->SpeciesId), "%s", bestGroup->SpeciesId.c_str());
    std::snprintf(outResult->DynamicPrefabPath, sizeof(outResult->DynamicPrefabPath), "%s",
                  bestDesc->DynamicFellingPrefabPath.c_str());
    return true;
}

void OnNavWalkableGeometryRequest(void*,
                                  std::uint64_t sceneId,
                                  const float* clipMin3,
                                  const float* clipMax3,
                                  Kite::SDK::NavWalkableEmitFn emit,
                                  void* emitUser) {
    std::lock_guard<std::mutex> lock(g_VolumesMutex);
    for (Data* d : g_TrackedVolumes) {
        if (!d || d->SceneId != sceneId || !d->Visible) continue;
        KiteFoliage::FoliagePhysicsPool::EmitNavMeshTrunkObstacles(*d, clipMin3, clipMax3, emit, emitUser);
    }
}

void SyncSpeciesGroupBatch(Data& data,
                           const float boundsMin[3],
                           const float boundsMax[3],
                           bool visible,
                           KiteFoliage::FoliageCellSpeciesGroup& sp) {
    if (sp.Instances.empty()) {
        if (sp.BatchId != 0ull && procGeoService->DestroyInstancedBatch) {
            procGeoService->DestroyInstancedBatch(procGeoService->User, g_Owner, data.SceneId, sp.BatchId);
            sp.BatchId = 0ull;
        }
        return;
    }
    Kite::SDK::InstancedBatchDescPOD desc{};
    desc.StructSize = sizeof(desc);
    desc.Version = Kite::SDK::Version;
    desc.SpeciesId = sp.SpeciesId.c_str();
    desc.MaterialPath = sp.MaterialPath.c_str();
    const char* meshPtrs[4]{
        sp.MeshPaths[0].c_str(), sp.MeshPaths[1].c_str(),
        sp.MeshPaths[2].c_str(), sp.MeshPaths[3].c_str()
    };
    desc.MeshPaths = meshPtrs;
    desc.LODDistances = sp.LODDistances.data();
    desc.LODCount = std::clamp<std::uint32_t>(sp.LODCount, 1u, 4u);
    desc.ShadowPolicy = sp.ShadowPolicy;
    desc.Visible = visible ? 1u : 0u;
    desc.RenderFlags = sp.EnableNanite ? 0u : Kite::SDK::kInstancedBatchFlagDisableNanite;
    std::copy_n(boundsMin, 3, desc.BoundsMin);
    std::copy_n(boundsMax, 3, desc.BoundsMax);
    desc.CullDistance = sp.CullDistance;
    desc.ScaleToZeroStart = sp.ScaleToZeroStart;
    desc.DitherTransitionWidth = sp.DitherTransitionWidth;
    desc.ImpostorAlbedoPath = sp.ImpostorAlbedoPath.c_str();
    desc.ImpostorNormalPath = sp.ImpostorNormalPath.c_str();
    desc.ImpostorDepthPath = sp.ImpostorDepthPath.c_str();
    desc.Instances = sp.Instances.data();
    desc.InstanceCount = static_cast<std::uint32_t>(sp.Instances.size());

    std::uint64_t assignedId = sp.BatchId;
    if (procGeoService->UpsertInstancedBatch(
            procGeoService->User, g_Owner, data.SceneId, sp.BatchId, &desc, &assignedId) ==
        Kite::SDK::ProceduralGeometryStatus::Ok) {
        sp.BatchId = assignedId;
        data.TotalGpuBatchUploads += 1ull;
    }
}

void SyncVolumeBatchesToGPU(Data& data) {
    if (!procGeoService || !procGeoService->UpsertInstancedBatch || g_Owner == 0ull || data.SceneId == 0ull) {
        return;
    }
    if (data.ContentRevision == data.LastSyncedContentRevision) {
        return;
    }
    for (auto& cell : data.Cells) {
        const bool vis = data.Visible && cell.Resident;
        for (auto& sp : cell.Species) {
            SyncSpeciesGroupBatch(data, cell.BoundsMin.data(), cell.BoundsMax.data(), vis, sp);
        }
    }
    for (auto& tile : data.ProceduralGrassTiles) {
        const float ox = static_cast<float>(tile.TileX) * tile.TileSizeMeters;
        const float oz = static_cast<float>(tile.TileZ) * tile.TileSizeMeters;
        const float bMin[3]{ox, -64.0f, oz};
        const float bMax[3]{ox + tile.TileSizeMeters, 256.0f, oz + tile.TileSizeMeters};
        const bool vis = data.Visible && tile.Resident;
        for (auto& sp : tile.Species) {
            SyncSpeciesGroupBatch(data, bMin, bMax, vis, sp);
        }
    }
    if (procGeoService->SetFoliageInteractionStamps) {
        procGeoService->SetFoliageInteractionStamps(
            procGeoService->User, g_Owner, data.SceneId,
            data.InteractionStamps.empty() ? nullptr : data.InteractionStamps.data(),
            static_cast<std::uint32_t>(data.InteractionStamps.size()));
    }
    data.LastSyncedContentRevision = data.ContentRevision;
}

void DestroyVolumeBatches(Data& data) {
    if (procGeoService && procGeoService->DestroyInstancedBatch && g_Owner != 0ull && data.SceneId != 0ull) {
        for (auto& cell : data.Cells) {
            for (auto& sp : cell.Species) {
                if (sp.BatchId != 0ull) {
                    procGeoService->DestroyInstancedBatch(procGeoService->User, g_Owner, data.SceneId, sp.BatchId);
                    sp.BatchId = 0ull;
                }
            }
            cell.BatchId = 0ull;
        }
        for (auto& tile : data.ProceduralGrassTiles) {
            for (auto& sp : tile.Species) {
                if (sp.BatchId != 0ull) {
                    procGeoService->DestroyInstancedBatch(procGeoService->User, g_Owner, data.SceneId, sp.BatchId);
                    sp.BatchId = 0ull;
                }
            }
        }
    }
    data.ProceduralGrassTiles.clear();
}

void MarkOverlappingCellsDirty(std::uint64_t sceneId, const float boundsMin[3], const float boundsMax[3]) {
    std::lock_guard<std::mutex> lock(g_VolumesMutex);
    for (Data* d : g_TrackedVolumes) {
        if (!d || d->SceneId != sceneId) continue;
        for (auto& cell : d->Cells) {
            if (cell.BoundsMax[0] >= boundsMin[0] && cell.BoundsMin[0] <= boundsMax[0] &&
                cell.BoundsMax[2] >= boundsMin[2] && cell.BoundsMin[2] <= boundsMax[2]) {
                cell.Dirty = true;
            }
        }
    }
}

void MarkOverlappingCellsDirty(std::uint64_t sceneId,
                               const float boundsMin[3],
                               const float boundsMax[3]);
void SyncVolumeBatchesToGPU(Data& data);

void OnRebakeImpostorEvent(void*,
                           std::uint64_t sceneId,
                           const char*,
                           const void* payloadBytes,
                           std::uint32_t byteSize) {
    std::string targetSpecies;
    if (payloadBytes && byteSize > 0u) {
        const char* chars = static_cast<const char*>(payloadBytes);
        std::size_t len = 0u;
        while (len < byteSize && chars[len] != '\0') ++len;
        targetSpecies.assign(chars, len);
    }
    const bool matchAll = targetSpecies.empty() || targetSpecies == "Default";
    std::lock_guard<std::mutex> lock(g_VolumesMutex);
    for (Data* vol : g_TrackedVolumes) {
        if (!vol || (sceneId != 0ull && vol->SceneId != sceneId)) continue;
        bool updatedAny = false;
        for (auto& sp : vol->SpeciesPalette) {
            if (!matchAll && sp.SpeciesId != targetSpecies) continue;
            if (sp.ImpostorAlbedoPath.empty())
                sp.ImpostorAlbedoPath = "Assets/Foliage/Impostors/" + sp.SpeciesId + "_albedo.kitetex";
            if (sp.ImpostorNormalPath.empty())
                sp.ImpostorNormalPath = "Assets/Foliage/Impostors/" + sp.SpeciesId + "_normal.kitetex";
            if (sp.ImpostorDepthPath.empty())
                sp.ImpostorDepthPath = "Assets/Foliage/Impostors/" + sp.SpeciesId + "_depth.kitetex";
            auto applyToGroup = [&](KiteFoliage::FoliageCellSpeciesGroup& g) {
                if (g.SpeciesId != sp.SpeciesId) return;
                g.ImpostorAlbedoPath = sp.ImpostorAlbedoPath;
                g.ImpostorNormalPath = sp.ImpostorNormalPath;
                g.ImpostorDepthPath = sp.ImpostorDepthPath;
            };
            for (auto& cell : vol->Cells) {
                for (auto& g : cell.Species) applyToGroup(g);
            }
            for (auto& tile : vol->ProceduralGrassTiles) {
                for (auto& g : tile.Species) applyToGroup(g);
            }
            updatedAny = true;
        }
        if (updatedAny) {
            vol->ContentRevision += 1ull;
            SyncVolumeBatchesToGPU(*vol);
        }
    }
}

void OnTerrainModifiedEvent(void*,
                            std::uint64_t sceneId,
                            const char*,
                            const void* payloadBytes,
                            std::uint32_t byteSize) {
    if (!payloadBytes || byteSize < sizeof(Kite::SDK::Contracts::TerrainModifiedEventV1)) return;
    Kite::SDK::Contracts::TerrainModifiedEventV1 evt{};
    std::memcpy(&evt, payloadBytes, sizeof(evt));
    MarkOverlappingCellsDirty(evt.SceneId != 0ull ? evt.SceneId : sceneId, evt.BoundsMin, evt.BoundsMax);
}

void OnSplineModifiedEvent(void*,
                           std::uint64_t sceneId,
                           const char*,
                           const void* payloadBytes,
                           std::uint32_t byteSize) {
    if (!payloadBytes || byteSize < sizeof(Kite::SDK::Contracts::SplineModifiedEventV1)) return;
    Kite::SDK::Contracts::SplineModifiedEventV1 evt{};
    std::memcpy(&evt, payloadBytes, sizeof(evt));
    const float expandedMin[3]{evt.BoundsMin[0] - 8.0f, evt.BoundsMin[1] - 8.0f, evt.BoundsMin[2] - 8.0f};
    const float expandedMax[3]{evt.BoundsMax[0] + 8.0f, evt.BoundsMax[1] + 8.0f, evt.BoundsMax[2] + 8.0f};
    MarkOverlappingCellsDirty(evt.SceneId != 0ull ? evt.SceneId : sceneId, expandedMin, expandedMax);
}

void OnFoliageExclusionCorridorEvent(void*,
                                      std::uint64_t sceneId,
                                      const char*,
                                      const void* payloadBytes,
                                      std::uint32_t byteSize) {
    if (!payloadBytes || byteSize < sizeof(Kite::SDK::Contracts::FoliageExclusionCorridorV1)) return;
    Kite::SDK::Contracts::FoliageExclusionCorridorV1 evt{};
    std::memcpy(&evt, payloadBytes, sizeof(evt));
    const std::uint64_t sid = (evt.SceneId != 0ull) ? evt.SceneId : sceneId;
    if (sid == 0ull || evt.SourceEntityId == 0ull) return;
    {
        std::lock_guard<std::mutex> lock(g_CorridorsMutex);
        if (evt.HalfWidthMeters > 0.0f) {
            g_SceneExclusionCorridors[sid][evt.SourceEntityId] = evt;
        } else {
            if (const auto it = g_SceneExclusionCorridors.find(sid); it != g_SceneExclusionCorridors.end()) {
                it->second.erase(evt.SourceEntityId);
            }
        }
    }
    MarkOverlappingCellsDirty(sid, evt.BoundsMin, evt.BoundsMax);
}

void OnTerrainDeformEvent(void*, std::uint64_t sceneId, const char*, const void* payloadBytes, std::uint32_t byteSize) {
    if (!payloadBytes || byteSize < sizeof(Kite::SDK::Contracts::TerrainDeformEventV1)) return;
    Kite::SDK::Contracts::TerrainDeformEventV1 evt{};
    std::memcpy(&evt, payloadBytes, sizeof(evt));
    const std::uint64_t sid = (evt.SceneId != 0ull) ? evt.SceneId : sceneId;
    if (sid == 0ull || (evt.Flags & Kite::SDK::TerrainDeformFlagFlattenFoliage) == 0u) return;
    const float r = std::max(0.5f, evt.RadiusMeters);
    const float bMin[3]{ static_cast<float>(evt.WorldPositionD[0]) - r,
                         static_cast<float>(evt.WorldPositionD[1]) - std::abs(evt.DepthDeltaMeters) - 1.0f,
                         static_cast<float>(evt.WorldPositionD[2]) - r };
    const float bMax[3]{ static_cast<float>(evt.WorldPositionD[0]) + r,
                         static_cast<float>(evt.WorldPositionD[1]) + std::max(1.0f, evt.RimHeightMeters) + 1.0f,
                         static_cast<float>(evt.WorldPositionD[2]) + r };
    MarkOverlappingCellsDirty(sid, bMin, bMax);
}

KiteFoliage::ScatterEnvironmentContext BuildScatterEnv(std::uint64_t sceneId) {
    auto env = KiteFoliage::FoliageScatterEngine::QueryEnvironmentFromSDK(
        busService, worldQueryService, g_Owner, sceneId);
    std::lock_guard<std::mutex> lock(g_CorridorsMutex);
    if (const auto it = g_SceneExclusionCorridors.find(sceneId); it != g_SceneExclusionCorridors.end()) {
        env.ExclusionCorridors.reserve(it->second.size());
        for (const auto& [srcId, cor] : it->second) {
            (void)srcId;
            env.ExclusionCorridors.push_back(cor);
        }
    }
    return env;
}

void ParsePayload(Data& d, const char* payload, std::uint32_t bytes) {
    KiteFoliage::FoliageContainer::ParseNativeVolumePayload(d, payload, bytes);
}

void* Create(void*, Kite::SDK::EntityRef entity, const char* payload, std::uint32_t bytes) {
    auto* d = new Data{};
    d->SceneId = entity.Scene;
    d->EntityId = entity.Entity;
    ParsePayload(*d, payload, bytes);
    std::lock_guard<std::mutex> lock(g_VolumesMutex);
    g_TrackedVolumes.push_back(d);
    return d;
}

void Destroy(void*, void* raw) {
    auto* d = static_cast<Data*>(raw);
    if (!d) return;
    if (d->VolumeAlive) {
        d->VolumeAlive->store(false, std::memory_order_release);
    }
    d->PhysicsPool.ClearAll(physicsService, g_Owner, d->SceneId);
    DestroyVolumeBatches(*d);
    {
        std::lock_guard<std::mutex> lock(g_VolumesMutex);
        std::erase(g_TrackedVolumes, d);
    }
    delete d;
}

bool Serialize(void*, const void* raw, Kite::SDK::TextSink sink, void* sinkUser) {
    const auto* d = static_cast<const Data*>(raw);
    if (!d || !sink) return false;
    const std::string payload = KiteFoliage::FoliageContainer::SerializeNativeVolumePayloadV2(*d);
    if (payload.empty()) return false;
    return sink(sinkUser, payload.data(), static_cast<std::uint32_t>(payload.size()));
}

void* Clone(void*, const void* srcRaw, Kite::SDK::EntityRef dstEntity, const Kite::SDK::EntityRemap*, std::uint32_t) {
    const auto* src = static_cast<const Data*>(srcRaw);
    if (!src) return nullptr;
    auto* copy = new Data(*src);
    copy->SceneId = dstEntity.Scene;
    copy->EntityId = dstEntity.Entity;
    copy->Running = false;
    copy->VolumeAlive = std::make_shared<std::atomic<bool>>(true);
    copy->PhysicsPool = KiteFoliage::FoliagePhysicsPool{};
    for (auto& cell : copy->Cells) {
        cell.BatchId = 0ull;
        for (auto& sp : cell.Species) sp.BatchId = 0ull;
    }
    std::lock_guard<std::mutex> lock(g_VolumesMutex);
    g_TrackedVolumes.push_back(copy);
    return copy;
}

void Start(void*, void* raw, Kite::SDK::EntityRef entity) {
    auto* d = static_cast<Data*>(raw);
    if (!d) return;
    d->SceneId = entity.Scene;
    d->EntityId = entity.Entity;
    d->Running = true;
    if (!d->DataPath.empty() && assetIOService && g_Owner != 0ull && d->Cells.empty()) {
        if (d->EnableStreaming) {
            if (KiteFoliage::FoliageContainer::ReadIndexFromVfs(
                    d->DataPath.c_str(), assetIOService, g_Owner, d->VfsIndex) &&
                d->VfsIndex.Valid) {
                d->CellSizeMeters = d->VfsIndex.CellSizeMeters;
            }
        } else {
            if (KiteFoliage::FoliageContainer::LoadVolumeFromVfsProject(
                    d->DataPath.c_str(), assetIOService, g_Owner, *d)) {
                for (auto& c : d->Cells) c.Resident = true;
            }
        }
    }
    if (!d->Overrides.empty() && !d->Cells.empty()) {
        for (auto& c : d->Cells) {
            const auto* ov = KiteFoliage::FoliageContainer::FindOrCreateOverride(
                d->Overrides, c.CellX, c.CellZ, false);
            if (ov && !ov->IsEmpty()) {
                // Ensure loaded cells retain non-felled/suppressed parity if v1 KTDC had stale data.
                for (auto& g : c.Species) {
                    std::erase_if(g.Instances, [&](const Kite::SDK::FoliageInstancePOD& inst) {
                        if ((inst.DensityAndMaskFlags & KiteFoliage::kFoliageInstanceFlagManual) != 0u) return false;
                        for (const auto& sk : ov->SuppressedKeys) {
                            if (sk.Seed == inst.Seed && (sk.SpeciesId.empty() || sk.SpeciesId == g.SpeciesId)) return true;
                        }
                        return false;
                    });
                }
            }
        }
    }
    SyncVolumeBatchesToGPU(*d);
}

void Stop(void*, void* raw, Kite::SDK::EntityRef) {
    auto* d = static_cast<Data*>(raw);
    if (!d) return;
    d->Running = false;
    d->PhysicsPool.ClearAll(physicsService, g_Owner, d->SceneId);
    DestroyVolumeBatches(*d);
}

void Update(void*, void* raw, Kite::SDK::EntityRef entity, Kite::SDK::Phase phase, float) {
    if (phase != Kite::SDK::Phase::Frame) return;
    auto* d = static_cast<Data*>(raw);
    if (!d) return;
    d->SceneId = entity.Scene;
    d->EntityId = entity.Entity;

    float obsPos[3]{0.0f, 0.0f, 0.0f};
    std::uint8_t hasObserver = 0u;
    if (simScaleService &&
        simScaleService->StructSize >= sizeof(Kite::SDK::SimulationScaleService) &&
        simScaleService->GetPrimaryObserverPosition &&
        g_Owner != 0ull && d->SceneId != 0ull) {
        simScaleService->GetPrimaryObserverPosition(
            simScaleService->User, g_Owner, d->SceneId, obsPos, &hasObserver);
    }

    if (d->EnableStreaming && hasObserver != 0u) {
        KiteFoliage::FoliageCellManager::UpdateStreamingResidencyD(
            *d, services, procGeoService, assetIOService, g_Owner,
            static_cast<double>(obsPos[0]), static_cast<double>(obsPos[2]), false, &g_PendingStreamingJobs);
    }
    bool hasProceduralGrass = false;
    for (const auto& sp : d->SpeciesPalette) {
        if (sp.IsProceduralOnly && sp.DensityPerSqM > 0.0f) {
            hasProceduralGrass = true;
            break;
        }
    }
    if (hasProceduralGrass && hasObserver != 0u && d->Visible) {
        const auto env = BuildScatterEnv(d->SceneId);
        KiteFoliage::FoliageProceduralGrassStreamer::UpdateRing(
            *d, services, procGeoService, g_Owner, env,
            static_cast<double>(obsPos[0]), static_cast<double>(obsPos[2]), true, &g_PendingStreamingJobs);
    }
    if (hasObserver != 0u && d->Visible) {
        d->PhysicsPool.Update(*d, physicsService, g_Owner, obsPos[0], obsPos[1], obsPos[2]);
    }

    bool rebuiltAny = false;
    for (const auto& c : d->Cells) {
        if (c.Dirty) { rebuiltAny = true; break; }
    }
    if (rebuiltAny && !d->SpeciesPalette.empty()) {
        const auto env = BuildScatterEnv(d->SceneId);
        for (auto& c : d->Cells) {
            if (!c.Dirty) continue;
            KiteFoliage::FoliageSpatialCell nextCell{};
            if (KiteFoliage::FoliageScatterEngine::ScatterCellDirect(
                    env, d->SpeciesPalette, c.CellX, c.CellZ, d->CellSizeMeters, 1u, nextCell)) {
                nextCell.Resident = c.Resident;
                const auto* ov = KiteFoliage::FoliageContainer::FindOrCreateOverride(
                    d->Overrides, c.CellX, c.CellZ, false);
                KiteFoliage::FoliageContainer::MergeProceduralCellWithOverrides(nextCell, ov, d->SpeciesPalette);
                for (auto& newSp : nextCell.Species) {
                    for (const auto& oldSp : c.Species) {
                        if (oldSp.SpeciesId == newSp.SpeciesId) {
                            newSp.BatchId = oldSp.BatchId;
                            break;
                        }
                    }
                }
                c = std::move(nextCell);
                ++d->ContentRevision;
            }
        }
    }
    SyncVolumeBatchesToGPU(*d);
}

void UpdateBatch(void*, void* const* instances, const Kite::SDK::EntityRef* entities,
                 std::uint32_t count, Kite::SDK::Phase phase, float dt) {
    for (std::uint32_t i = 0u; i < count; ++i) {
        Update(nullptr, instances[i], entities[i], phase, dt);
    }
}

} // namespace

KITE_PLUGIN_EXPORT std::uint32_t kite_foliage_get_api_version() noexcept {
    return 1u;
}

KITE_PLUGIN_EXPORT bool kite_foliage_scatter_region(void* compPtr,
                                                    std::int32_t minCellX,
                                                    std::int32_t minCellZ,
                                                    std::int32_t maxCellX,
                                                    std::int32_t maxCellZ,
                                                    std::uint32_t seedOffset) noexcept {
    auto* d = static_cast<Data*>(compPtr);
    if (!d || minCellX > maxCellX || minCellZ > maxCellZ) return false;
    const auto env = BuildScatterEnv(d->SceneId);
    for (std::int32_t cz = minCellZ; cz <= maxCellZ; ++cz) {
        for (std::int32_t cx = minCellX; cx <= maxCellX; ++cx) {
            KiteFoliage::FoliageSpatialCell built{};
            if (!KiteFoliage::FoliageScatterEngine::ScatterCellDirect(
                    env, d->SpeciesPalette, cx, cz, d->CellSizeMeters, seedOffset, built)) {
                continue;
            }
            const auto* ov = KiteFoliage::FoliageContainer::FindOrCreateOverride(
                d->Overrides, cx, cz, false);
            KiteFoliage::FoliageContainer::MergeProceduralCellWithOverrides(built, ov, d->SpeciesPalette);
            d->ContentRevision += 1ull;
            bool replaced = false;
            for (auto& existing : d->Cells) {
                if (existing.CellX == cx && existing.CellZ == cz) {
                    for (auto& newSp : built.Species) {
                        for (const auto& oldSp : existing.Species) {
                            if (oldSp.SpeciesId == newSp.SpeciesId) {
                                newSp.BatchId = oldSp.BatchId;
                                break;
                            }
                        }
                    }
                    existing = std::move(built);
                    replaced = true;
                    break;
                }
            }
            if (!replaced) {
                d->Cells.push_back(std::move(built));
            }
        }
    }
    SyncVolumeBatchesToGPU(*d);
    return true;
}

KITE_PLUGIN_EXPORT std::uint32_t kite_foliage_get_cell_count(const void* compPtr) noexcept {
    const auto* d = static_cast<const Data*>(compPtr);
    return d ? static_cast<std::uint32_t>(d->Cells.size()) : 0u;
}

KITE_PLUGIN_EXPORT std::uint32_t kite_foliage_get_dirty_cell_count(const void* compPtr) noexcept {
    const auto* d = static_cast<const Data*>(compPtr);
    if (!d) return 0u;
    std::uint32_t n = 0u;
    for (const auto& c : d->Cells) {
        if (c.Dirty) ++n;
    }
    return n;
}

KITE_PLUGIN_EXPORT std::uint32_t kite_foliage_get_instance_count(const void* compPtr) noexcept {
    const auto* d = static_cast<const Data*>(compPtr);
    if (!d) return 0u;
    std::uint32_t total = 0u;
    for (const auto& c : d->Cells) {
        for (const auto& s : c.Species) {
            total += static_cast<std::uint32_t>(s.Instances.size());
        }
    }
    return total;
}

KITE_PLUGIN_EXPORT bool kite_foliage_rebuild_cell_async(void* compPtr,
                                                        std::int32_t cellX,
                                                        std::int32_t cellZ,
                                                        std::uint32_t seedOffset) noexcept {
    auto* d = static_cast<Data*>(compPtr);
    if (!d) return false;
    const auto env = BuildScatterEnv(d->SceneId);
    const bool submitted = KiteFoliage::FoliageCellManager::RebuildCellAsync(
        services, g_Owner, d, d->VolumeAlive, env, cellX, cellZ, seedOffset, &g_CompletedAsyncJobs);
    if (submitted) {
        g_SubmittedAsyncJobs.fetch_add(1u, std::memory_order_relaxed);
    }
    return submitted;
}

KITE_PLUGIN_EXPORT void kite_foliage_tick_streaming(void* compPtr,
                                                    float observerX,
                                                    float observerZ) noexcept {
    auto* d = static_cast<Data*>(compPtr);
    if (!d) return;
    KiteFoliage::FoliageCellManager::UpdateStreamingResidency(
        *d, procGeoService, assetIOService, g_Owner, observerX, observerZ);
    SyncVolumeBatchesToGPU(*d);
}

KITE_PLUGIN_EXPORT KiteFoliage::CellStreamingStats kite_foliage_get_streaming_stats(const void* compPtr) noexcept {
    const auto* d = static_cast<const Data*>(compPtr);
    if (!d) return {};
    const std::uint32_t submitted = g_SubmittedAsyncJobs.load(std::memory_order_relaxed);
    const std::uint32_t completed = g_CompletedAsyncJobs.load(std::memory_order_acquire);
    const std::uint32_t pendingAsync = (submitted > completed) ? (submitted - completed) : 0u;
    const std::uint32_t pendingStream = g_PendingStreamingJobs.load(std::memory_order_acquire);
    return KiteFoliage::FoliageCellManager::ComputeStats(*d, pendingAsync + pendingStream);
}

KITE_PLUGIN_EXPORT void kite_foliage_sync_batches(void* compPtr) noexcept {
    auto* d = static_cast<Data*>(compPtr);
    if (!d) return;
    d->ContentRevision += 1ull;
    SyncVolumeBatchesToGPU(*d);
}

KITE_PLUGIN_EXPORT std::uint64_t kite_foliage_get_gpu_upload_count(const void* compPtr) noexcept {
    const auto* d = static_cast<const Data*>(compPtr);
    return d ? d->TotalGpuBatchUploads : 0ull;
}

KITE_PLUGIN_EXPORT void kite_foliage_tick_streaming_d(void* compPtr,
                                                      double observerX,
                                                      double observerZ,
                                                      bool asyncLoad) noexcept {
    auto* d = static_cast<Data*>(compPtr);
    if (!d) return;
    KiteFoliage::FoliageCellManager::UpdateStreamingResidencyD(
        *d, services, procGeoService, assetIOService, g_Owner,
        observerX, observerZ, asyncLoad, &g_PendingStreamingJobs);
    SyncVolumeBatchesToGPU(*d);
}

KITE_PLUGIN_EXPORT void kite_foliage_tick_procedural_grass(void* compPtr,
                                                             double anchorX,
                                                             double anchorZ,
                                                             bool asyncWorkers) noexcept {
    auto* d = static_cast<Data*>(compPtr);
    if (!d) return;
    const auto env = BuildScatterEnv(d->SceneId);
    KiteFoliage::FoliageProceduralGrassStreamer::UpdateRing(
        *d, services, procGeoService, g_Owner, env,
        anchorX, anchorZ, asyncWorkers, &g_PendingStreamingJobs);
    SyncVolumeBatchesToGPU(*d);
}

KITE_PLUGIN_EXPORT void* kite_foliage_find_volume(std::uint64_t sceneId, std::uint64_t entityId) noexcept {
    std::lock_guard<std::mutex> lock(g_VolumesMutex);
    for (Data* d : g_TrackedVolumes) {
        if (d && d->SceneId == sceneId && d->EntityId == entityId) {
            return d;
        }
    }
    return nullptr;
}

KITE_PLUGIN_EXPORT bool kite_foliage_is_cell_resident(const void* compPtr,
                                                       std::int32_t cellX,
                                                       std::int32_t cellZ) noexcept {
    const auto* d = static_cast<const Data*>(compPtr);
    if (!d) return false;
    for (const auto& c : d->Cells) {
        if (c.CellX == cellX && c.CellZ == cellZ) {
            return c.Resident;
        }
    }
    return false;
}

KITE_PLUGIN_EXPORT void kite_foliage_update_physics_pool(void* compPtr,
                                                         float observerX,
                                                         float observerY,
                                                         float observerZ) noexcept {
    auto* d = static_cast<Data*>(compPtr);
    if (!d) return;
    d->PhysicsPool.Update(*d, physicsService, g_Owner, observerX, observerY, observerZ);
}

KITE_PLUGIN_EXPORT void kite_foliage_get_physics_pool_stats(const void* compPtr,
                                                            std::uint32_t* outActive,
                                                            std::uint32_t* outEligible,
                                                            bool* outSaturated) noexcept {
    const auto* d = static_cast<const Data*>(compPtr);
    if (outActive) *outActive = d ? d->PhysicsPool.Stats.ActiveColliderCount : 0u;
    if (outEligible) *outEligible = d ? d->PhysicsPool.Stats.EligibleTrunkCount : 0u;
    if (outSaturated) *outSaturated = d ? d->PhysicsPool.Stats.PoolSaturated : false;
}

KITE_PLUGIN_EXPORT std::uint32_t kite_foliage_get_exclusion_corridor_count(std::uint64_t sceneId) noexcept {
    std::lock_guard<std::mutex> lock(g_CorridorsMutex);
    const auto it = g_SceneExclusionCorridors.find(sceneId);
    return (it != g_SceneExclusionCorridors.end()) ? static_cast<std::uint32_t>(it->second.size()) : 0u;
}

KITE_PLUGIN_EXPORT bool kite_foliage_save_volume_data(void* compPtr, const char* projectRelativePath) noexcept {
    auto* d = static_cast<Data*>(compPtr);
    if (!d) return false;
    const char* path = (projectRelativePath && projectRelativePath[0] != '\0')
        ? projectRelativePath
        : d->DataPath.c_str();
    if (!path || path[0] == '\0' || !assetIOService || g_Owner == 0ull) return false;
    return KiteFoliage::FoliageContainer::SaveVolumeToVfsProject(path, *d, assetIOService, g_Owner);
}

KITE_PLUGIN_EXPORT bool kite_foliage_load_species_asset(void* compPtr, const char* projectRelativePath) noexcept {
    auto* d = static_cast<Data*>(compPtr);
    if (!d || !projectRelativePath || projectRelativePath[0] == '\0' || !assetIOService ||
        !assetIOService->ReadVfsBinary || g_Owner == 0ull) {
        return false;
    }
    struct StrSink { std::string Text; } sinkUser;
    auto sink = [](void* u, const void* ptr, std::uint64_t sz) -> bool {
        auto* s = static_cast<StrSink*>(u);
        if (!s || (!ptr && sz > 0ull)) return false;
        s->Text.append(static_cast<const char*>(ptr), static_cast<std::size_t>(sz));
        return true;
    };
    if (assetIOService->ReadVfsBinary(
            assetIOService->User, g_Owner, projectRelativePath, sink, &sinkUser) !=
            Kite::SDK::AssetIOStatus::Ok ||
        sinkUser.Text.empty()) {
        return false;
    }
    KiteFoliage::FoliageSpeciesRuntimeDesc parsed{};
    if (!KiteFoliage::FoliageContainer::ParseSpeciesAssetDSL(sinkUser.Text.data(), sinkUser.Text.size(), parsed)) {
        return false;
    }
    parsed.SpeciesAssetPath = projectRelativePath;
    for (auto& existing : d->SpeciesPalette) {
        if (existing.SpeciesId == parsed.SpeciesId) {
            existing = std::move(parsed);
            d->ContentRevision += 1ull;
            return true;
        }
    }
    d->SpeciesPalette.push_back(std::move(parsed));
    d->ContentRevision += 1ull;
    return true;
}

KITE_PLUGIN_EXPORT void kite_foliage_mark_content_dirty(void* compPtr) noexcept {
    if (auto* d = static_cast<Data*>(compPtr)) {
        d->ContentRevision += 1ull;
    }
}

#if defined(KITE_PLUGIN_DESCRIPTOR) && defined(KITE_PLUGIN_ID) && defined(KITE_PLUGIN_MODULE_NAME)
KITE_PLUGIN_DESCRIPTOR(KITE_PLUGIN_ID, KITE_PLUGIN_MODULE_NAME)
#endif

KITE_PLUGIN_EXPORT bool kite_plugin_start(const Kite::PluginRuntime::PluginHostApi* host) noexcept {
    try {
        if (!host || host->struct_size != sizeof(*host) ||
            host->abi_version != Kite::PluginRuntime::kPluginAbiVersion || !host->get_service) {
            return false;
        }
        services = static_cast<const Kite::SDK::RuntimeServices*>(
            host->get_service(host->user_data, Kite::SDK::RuntimeService, sizeof(Kite::SDK::RuntimeServices)));
        if (!services || services != KiteRuntimeHost_GetV1()) return false;
        g_Owner = host->owner_id;

        procGeoService = static_cast<const Kite::SDK::ProceduralGeometryService*>(
            host->get_service(host->user_data, Kite::SDK::ProceduralGeometryServiceId,
                              sizeof(Kite::SDK::ProceduralGeometryService)));
        physicsService = static_cast<const Kite::SDK::PhysicsService*>(
            host->get_service(host->user_data, Kite::SDK::PhysicsServiceId, sizeof(Kite::SDK::PhysicsService)));
        navService = static_cast<const Kite::SDK::NavigationService*>(
            host->get_service(host->user_data, Kite::SDK::NavigationServiceId, sizeof(Kite::SDK::NavigationService)));
        assetIOService = static_cast<const Kite::SDK::AssetIOService*>(
            host->get_service(host->user_data, Kite::SDK::AssetIOServiceId, sizeof(Kite::SDK::AssetIOService)));
        worldQueryService = static_cast<const Kite::SDK::WorldQueryService*>(
            host->get_service(host->user_data, Kite::SDK::WorldQueryServiceId, sizeof(Kite::SDK::WorldQueryService)));
        busService = static_cast<const Kite::SDK::PluginBusService*>(
            host->get_service(host->user_data, Kite::SDK::PluginBusServiceId, sizeof(Kite::SDK::PluginBusService)));
        simScaleService = static_cast<const Kite::SDK::SimulationScaleService*>(
            host->get_service(host->user_data, Kite::SDK::SimulationScaleServiceId,
                              sizeof(Kite::SDK::SimulationScaleService)));

        if (busService && busService->SubscribePluginEvent) {
            (void)busService->SubscribePluginEvent(busService->User, g_Owner, Kite::SDK::Contracts::kTerrainModifiedEventTopic, &OnTerrainModifiedEvent, nullptr, &g_TerrainModSubId);
            (void)busService->SubscribePluginEvent(busService->User, g_Owner, Kite::SDK::Contracts::kSplineModifiedEventTopic, &OnSplineModifiedEvent, nullptr, &g_SplineModSubId);
            (void)busService->SubscribePluginEvent(busService->User, g_Owner, Kite::SDK::Contracts::kFoliageExclusionCorridorTopic, &OnFoliageExclusionCorridorEvent, nullptr, &g_ExclusionCorridorSubId);
            (void)busService->SubscribePluginEvent(busService->User, g_Owner, Kite::SDK::Contracts::kTerrainDeformEventTopic, &OnTerrainDeformEvent, nullptr, &g_TerrainDeformSubId);
            (void)busService->SubscribePluginEvent(busService->User, g_Owner, "foliage.editor.rebake_impostor", &OnRebakeImpostorEvent, nullptr, &g_RebakeImpostorSubId);
        }
        if (navService && navService->RegisterWalkableGeometryProvider) {
            (void)navService->RegisterWalkableGeometryProvider(
                navService->User, g_Owner, kFoliageNavProviderId, &OnNavWalkableGeometryRequest, nullptr);
        }
        if (worldQueryService &&
            worldQueryService->StructSize >= sizeof(Kite::SDK::WorldQueryService) &&
            worldQueryService->RegisterFoliageInteractionProvider) {
            (void)worldQueryService->RegisterFoliageInteractionProvider(
                worldQueryService->User, g_Owner, kFoliageInteractProviderId, &OnFellFoliageInstance, nullptr);
        }

        Kite::SDK::ComponentType type{};
        type.StructSize = sizeof(type);
        type.TypeId = "kite.foliage/FoliageVolume";
        type.Schema = 1;
        type.Required = false;
        type.Create = Create;
        type.Destroy = Destroy;
        type.Serialize = Serialize;
        type.Clone = Clone;
        type.Start = Start;
        type.Stop = Stop;
        type.Update = Update;
        type.UpdateBatch = UpdateBatch;
        return services->RegisterComponent(services->User, g_Owner, &type);
    } catch (...) {
        return false;
    }
}

KITE_PLUGIN_EXPORT void kite_plugin_stop() noexcept {
    if (worldQueryService &&
        worldQueryService->StructSize >= sizeof(Kite::SDK::WorldQueryService) &&
        worldQueryService->UnregisterFoliageInteractionProvider &&
        g_Owner != 0ull) {
        worldQueryService->UnregisterFoliageInteractionProvider(
            worldQueryService->User, g_Owner, kFoliageInteractProviderId);
    }
    if (navService && navService->UnregisterWalkableGeometryProvider && g_Owner != 0ull) {
        navService->UnregisterWalkableGeometryProvider(navService->User, g_Owner, kFoliageNavProviderId);
    }
    if (busService && busService->UnsubscribePluginEvent && g_Owner != 0ull) {
        if (g_TerrainModSubId != 0ull) { busService->UnsubscribePluginEvent(busService->User, g_Owner, g_TerrainModSubId); g_TerrainModSubId = 0ull; }
        if (g_SplineModSubId != 0ull) { busService->UnsubscribePluginEvent(busService->User, g_Owner, g_SplineModSubId); g_SplineModSubId = 0ull; }
        if (g_ExclusionCorridorSubId != 0ull) { busService->UnsubscribePluginEvent(busService->User, g_Owner, g_ExclusionCorridorSubId); g_ExclusionCorridorSubId = 0ull; }
        if (g_TerrainDeformSubId != 0ull) { busService->UnsubscribePluginEvent(busService->User, g_Owner, g_TerrainDeformSubId); g_TerrainDeformSubId = 0ull; }
        if (g_RebakeImpostorSubId != 0ull) { busService->UnsubscribePluginEvent(busService->User, g_Owner, g_RebakeImpostorSubId); g_RebakeImpostorSubId = 0ull; }
    }
    {
        std::lock_guard<std::mutex> lock(g_CorridorsMutex);
        g_SceneExclusionCorridors.clear();
    }
    {
        std::lock_guard<std::mutex> lock(g_VolumesMutex);
        for (Data* d : g_TrackedVolumes) {
            if (!d) continue;
            if (d->VolumeAlive) d->VolumeAlive->store(false, std::memory_order_release);
            d->PhysicsPool.ClearAll(physicsService, g_Owner, d->SceneId);
            DestroyVolumeBatches(*d);
        }
        g_TrackedVolumes.clear();
    }
    simScaleService = nullptr;
    busService = nullptr;
    worldQueryService = nullptr;
    assetIOService = nullptr;
    navService = nullptr;
    physicsService = nullptr;
    procGeoService = nullptr;
    services = nullptr;
    g_Owner = 0ull;
}
