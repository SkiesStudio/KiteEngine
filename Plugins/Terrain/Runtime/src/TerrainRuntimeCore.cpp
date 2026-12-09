#include "TerrainRuntimeInternal.hpp"
#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>
#include <utility>

namespace KiteTerrain::detail {

namespace {

constexpr std::uint64_t kTerrainWalkableProviderId = 1u;
constexpr std::uint64_t kTerrainWorldQueryProviderId = 1u;

const Kite::SDK::Contracts::TerrainSurfaceInterfaceV1 g_TerrainSurfaceInterface{
    sizeof(Kite::SDK::Contracts::TerrainSurfaceInterfaceV1),
    Kite::SDK::Version,
    nullptr,
    &PluginBusSampleSurface
};

const Kite::SDK::Contracts::TerrainFlowmapInterfaceV1 g_TerrainFlowmapInterface{
    sizeof(Kite::SDK::Contracts::TerrainFlowmapInterfaceV1),
    Kite::SDK::Version,
    nullptr,
    &PluginBusSampleFlowmap
};

const Kite::SDK::Contracts::TerrainBasinCarveInterfaceV1 g_TerrainBasinCarveInterface{
    sizeof(Kite::SDK::Contracts::TerrainBasinCarveInterfaceV1),
    Kite::SDK::Version,
    nullptr,
    &PluginBusCarveLakeBasin
};

void EncodeTransform10(const Kite::SDK::Transform& xf, std::array<float, 10>& out) noexcept {
    out[0] = xf.Position[0]; out[1] = xf.Position[1]; out[2] = xf.Position[2];
    out[3] = xf.Rotation[0]; out[4] = xf.Rotation[1]; out[5] = xf.Rotation[2]; out[6] = xf.Rotation[3];
    out[7] = xf.Scale[0];    out[8] = xf.Scale[1];    out[9] = xf.Scale[2];
}

bool TransformsDiffer10(const std::array<float, 10>& a, const std::array<float, 10>& b) noexcept {
    for (std::size_t i = 0u; i < 10u; ++i) {
        if (std::abs(a[i] - b[i]) > 1e-4f) return true;
    }
    return false;
}

bool IsSplineOrJunctionAlive(const TerrainRuntimeState& st, std::uint64_t sceneId, std::uint64_t entityId) {
    if (!st.BusService || !st.BusService->QueryPluginInterface || st.Owner == 0u || sceneId == 0u || entityId == 0u) {
        return true;
    }
    if (const auto* splineApi = static_cast<const Kite::SDK::Contracts::SplineCurveInterfaceV1*>(
            st.BusService->QueryPluginInterface(
                st.BusService->User, st.Owner, Kite::SDK::Contracts::kSplineCurveInterfaceV1,
                sizeof(Kite::SDK::Contracts::SplineCurveInterfaceV1)))) {
        float len = 0.0f;
        if (splineApi->GetTotalLength && splineApi->GetTotalLength(splineApi->User, sceneId, entityId, &len) && len > 1e-4f) {
            return true;
        }
    }
    if (const auto* junctionApi = static_cast<const Kite::SDK::Contracts::SplineJunctionInterfaceV1*>(
            st.BusService->QueryPluginInterface(
                st.BusService->User, st.Owner, Kite::SDK::Contracts::kSplineJunctionInterfaceV1,
                sizeof(Kite::SDK::Contracts::SplineJunctionInterfaceV1)))) {
        Kite::SDK::Contracts::SplineJunctionFootprintV1 fp{};
        fp.StructSize = sizeof(fp);
        fp.Version = Kite::SDK::Version;
        if (junctionApi->GetJunctionFootprint &&
            junctionApi->GetJunctionFootprint(junctionApi->User, sceneId, entityId, &fp) && fp.Valid != 0u) {
            return true;
        }
    }
    return false;
}

} // namespace

TerrainRuntimeState& RuntimeState() noexcept {
    static TerrainRuntimeState s_State;
    return s_State;
}

KiteTerrain::TerrainStreamPager* GetOrCreateStreamPager(Data& data) {
    auto& st = RuntimeState();
    auto it = st.StreamPagers.find(&data);
    if (it != st.StreamPagers.end()) return it->second.get();
    auto pager = std::make_unique<KiteTerrain::TerrainStreamPager>();
    KiteTerrain::TerrainStreamingConfig cfg{};
    cfg.Enabled = data.EnableStreaming;
    cfg.StreamInRadius = data.StreamInRadius;
    cfg.StreamOutRadius = data.StreamOutRadius;
    cfg.RamBudgetBytes = data.StreamRamBudgetBytes;
    cfg.VramBudgetBytes = data.StreamVramBudgetBytes;
    cfg.MaxConcurrentLoads = data.StreamMaxConcurrentLoads;
    if (!data.DataPath.empty() && st.AssetIOService && st.Owner != 0u) {
        if (!pager->InitializeFromVfs(data.DataPath.c_str(), st.AssetIOService, st.Owner, data, cfg)) {
            pager->InitializeInMemory(data, cfg);
        }
    } else {
        pager->InitializeInMemory(data, cfg);
    }
    auto* raw = pager.get();
    st.StreamPagers.emplace(&data, std::move(pager));
    return raw;
}

KiteTerrain::TerrainStreamPager* FindStreamPager(Data* data) noexcept {
    if (!data) return nullptr;
    auto& st = RuntimeState();
    const auto it = st.StreamPagers.find(data);
    return (it != st.StreamPagers.end()) ? it->second.get() : nullptr;
}

KiteTerrain::TerrainWorldGrid* GetOrCreateWorldGrid(Data& data) {
    auto& st = RuntimeState();
    auto it = st.WorldGrids.find(&data);
    if (it != st.WorldGrids.end()) return it->second.get();
    auto grid = std::make_unique<KiteTerrain::TerrainWorldGrid>();
    grid->Configure(data.WorldGridConfig);
    auto* raw = grid.get();
    st.WorldGrids.emplace(&data, std::move(grid));
    return raw;
}

KiteTerrain::TerrainWorldGrid* FindWorldGrid(Data* data) noexcept {
    if (!data) return nullptr;
    auto& st = RuntimeState();
    const auto it = st.WorldGrids.find(data);
    return (it != st.WorldGrids.end()) ? it->second.get() : nullptr;
}

KiteTerrain::TerrainHeightfieldAtlas* GetOrCreateHeightfieldAtlas(Data& data) {
    auto& st = RuntimeState();
    if (auto it = st.HeightfieldAtlases.find(&data); it != st.HeightfieldAtlases.end()) {
        return it->second.get();
    }
    auto atlas = std::make_unique<KiteTerrain::TerrainHeightfieldAtlas>();
    auto* raw = atlas.get();
    st.HeightfieldAtlases.emplace(&data, std::move(atlas));
    return raw;
}

KiteTerrain::TerrainHeightfieldAtlas* FindHeightfieldAtlas(Data* data) noexcept {
    if (!data) return nullptr;
    auto& st = RuntimeState();
    const auto it = st.HeightfieldAtlases.find(data);
    return (it != st.HeightfieldAtlases.end()) ? it->second.get() : nullptr;
}

void DestroyHeightfieldAtlas(Data& data) {
    auto& st = RuntimeState();
    if (auto it = st.HeightfieldAtlases.find(&data); it != st.HeightfieldAtlases.end()) {
        if (it->second) it->second->Destroy(st.ProcGeoService, st.Owner, data);
        st.HeightfieldAtlases.erase(it);
    }
}

void SyncTerrainVisualRepresentation(Data& data,
                                     bool forceAll,
                                     const float* optionalLocalMin3,
                                     const float* optionalLocalMax3) {
    auto& st = RuntimeState();
    if (data.RenderMode == KiteTerrain::TerrainRenderMode::GPUHeightfieldClipmap || data.ClipmapConfig.Enabled) {
        auto* atlas = GetOrCreateHeightfieldAtlas(data);
        Kite::SDK::Transform t{{0.0f, 0.0f, 0.0f}, {1.0f, 0.0f, 0.0f, 0.0f}, {1.0f, 1.0f, 1.0f}};
        if (st.Services && st.Services->GetTransform && data.SceneId != 0u && data.EntityId != 0u) {
            (void)st.Services->GetTransform(st.Services->User, st.Owner, {data.SceneId, data.EntityId}, &t);
        }
        if (optionalLocalMin3 && optionalLocalMax3) {
            const double minWX = static_cast<double>(t.Position[0]) + static_cast<double>(optionalLocalMin3[0]);
            const double minWZ = static_cast<double>(t.Position[2]) + static_cast<double>(optionalLocalMin3[2]);
            const double maxWX = static_cast<double>(t.Position[0]) + static_cast<double>(optionalLocalMax3[0]);
            const double maxWZ = static_cast<double>(t.Position[2]) + static_cast<double>(optionalLocalMax3[2]);
            if (!atlas->MarkWorldRectDirty(minWX, minWZ, maxWX, maxWZ)) {
                atlas->MarkAllDirty();
            }
        } else if (forceAll) {
            atlas->MarkAllDirty();
        }
        double obsD[3]{
            static_cast<double>(t.Position[0]) + 0.5 * static_cast<double>(data.Width > 0u ? data.Width - 1u : 0u) * data.Spacing * t.Scale[0],
            static_cast<double>(t.Position[1]) + static_cast<double>(data.Elevation),
            static_cast<double>(t.Position[2]) + 0.5 * static_cast<double>(data.Depth > 0u ? data.Depth - 1u : 0u) * data.Spacing * t.Scale[2]
        };
        if (st.SimScaleService && st.SimScaleService->GetPrimaryObserverPosition &&
            st.SimScaleService->StructSize >= sizeof(Kite::SDK::SimulationScaleService)) {
            float queried[3]{};
            std::uint8_t hasObs = 0u;
            if (st.SimScaleService->GetPrimaryObserverPosition(
                    st.SimScaleService->User, st.Owner, data.SceneId, queried, &hasObs) == Kite::SDK::SimulationScaleStatus::Ok &&
                hasObs != 0u) {
                obsD[0] = queried[0]; obsD[1] = queried[1]; obsD[2] = queried[2];
            }
        }
        (void)atlas->Sync(st.Services, st.ProcGeoService, st.AssetIOService, st.Owner, data, FindWorldGrid(&data), t, obsD, forceAll);
        return;
    }
    KiteTerrain::TerrainMeshBuilder::SyncChunkMeshesAndMaterials(
        st.Services, st.ProcGeoService, st.Owner, data, forceAll, st.AssetIOService);
}

KiteTerrain::TerrainStreamPager::ChunkEventFn MakeStreamingMountCallback(Data& data) {
    return [&data](std::uint32_t, const KiteTerrain::StreamedChunkSlot& slot) {
        auto& st = RuntimeState();
        if (data.Running) {
            KiteTerrain::TerrainPhysics::SyncSingleChunkPhysicsBodyFromPayload(
                st.Services, st.PhysicsService, st.Owner, data, slot.Payload);
        }
        if (st.NavService && st.NavService->InvalidateWalkableBounds && data.SceneId != 0u) {
            st.NavService->InvalidateWalkableBounds(
                st.NavService->User, st.Owner, data.SceneId, slot.WorldBoundsMin.data(), slot.WorldBoundsMax.data());
        }
    };
}

KiteTerrain::TerrainStreamPager::ChunkEventFn MakeStreamingEvictCallback(Data& data) {
    return [&data](std::uint32_t chunkIdx, const KiteTerrain::StreamedChunkSlot& slot) {
        auto& st = RuntimeState();
        KiteTerrain::TerrainPhysics::DestroySingleChunkPhysicsBody(st.PhysicsService, st.Owner, data, chunkIdx);
        if (st.NavService && st.NavService->InvalidateWalkableBounds && data.SceneId != 0u) {
            st.NavService->InvalidateWalkableBounds(
                st.NavService->User, st.Owner, data.SceneId, slot.WorldBoundsMin.data(), slot.WorldBoundsMax.data());
        }
    };
}

void TrackInstance(Kite::SDK::EntityRef entity, Data* instance) {
    if (!instance) return;
    auto& st = RuntimeState();
    std::lock_guard<std::mutex> lock(st.InstancesMutex);
    for (auto& entry : st.TrackedInstances) {
        if (entry.Instance == instance) { entry.Entity = entity; return; }
    }
    st.TrackedInstances.push_back(TrackedTerrain{entity, instance});
}

void UntrackInstance(Data* instance) {
    auto& st = RuntimeState();
    st.PendingErosionUndo.erase(instance);
    std::lock_guard<std::mutex> lock(st.InstancesMutex);
    st.TrackedInstances.erase(
        std::remove_if(st.TrackedInstances.begin(), st.TrackedInstances.end(),
                       [instance](const TrackedTerrain& e) { return e.Instance == instance; }),
        st.TrackedInstances.end());
}

void TransformPoint(const Kite::SDK::Transform& t, const float* point, float* out) noexcept {
    const float v[]{point[0] * t.Scale[0], point[1] * t.Scale[1], point[2] * t.Scale[2]};
    const auto* q = t.Rotation;
    const float cross[]{2.0f * (q[2] * v[2] - q[3] * v[1]),
                        2.0f * (q[3] * v[0] - q[1] * v[2]),
                        2.0f * (q[1] * v[1] - q[2] * v[0])};
    out[0] = t.Position[0] + v[0] + q[0] * cross[0] + q[2] * cross[2] - q[3] * cross[1];
    out[1] = t.Position[1] + v[1] + q[0] * cross[1] + q[3] * cross[0] - q[1] * cross[2];
    out[2] = t.Position[2] + v[2] + q[0] * cross[2] + q[1] * cross[1] - q[2] * cross[0];
}

void NotifyTerrainModified(const Data& data, const float localMin3[3], const float localMax3[3], std::uint32_t modMask) {
    auto& st = RuntimeState();
    if (data.SceneId == 0u || modMask == 0u) return;
    Kite::SDK::Transform t{{0.f, 0.f, 0.f}, {1.f, 0.f, 0.f, 0.f}, {1.f, 1.f, 1.f}};
    if (st.Services && st.Services->GetTransform && data.EntityId != 0u) {
        (void)st.Services->GetTransform(st.Services->User, st.Owner, {data.SceneId, data.EntityId}, &t);
    }
    float worldMin[3]{std::numeric_limits<float>::max(), std::numeric_limits<float>::max(), std::numeric_limits<float>::max()};
    float worldMax[3]{std::numeric_limits<float>::lowest(), std::numeric_limits<float>::lowest(), std::numeric_limits<float>::lowest()};
    for (int ix = 0; ix < 2; ++ix) {
        for (int iy = 0; iy < 2; ++iy) {
            for (int iz = 0; iz < 2; ++iz) {
                const float corner[3]{ix ? localMax3[0] : localMin3[0], iy ? localMax3[1] : localMin3[1], iz ? localMax3[2] : localMin3[2]};
                float worldCorner[3]{};
                TransformPoint(t, corner, worldCorner);
                for (int a = 0; a < 3; ++a) {
                    worldMin[a] = std::min(worldMin[a], worldCorner[a]);
                    worldMax[a] = std::max(worldMax[a], worldCorner[a]);
                }
            }
        }
    }
    if ((modMask & 0x3u) != 0u && st.NavService && st.NavService->InvalidateWalkableBounds) {
        st.NavService->InvalidateWalkableBounds(st.NavService->User, st.Owner, data.SceneId, worldMin, worldMax);
    }
    if (st.BusService && st.BusService->PublishPluginEvent) {
        Kite::SDK::Contracts::TerrainModifiedEventV1 evt{};
        evt.StructSize = sizeof(evt);
        evt.Version = Kite::SDK::Version;
        evt.SceneId = data.SceneId;
        std::memcpy(evt.BoundsMin, worldMin, sizeof(evt.BoundsMin));
        std::memcpy(evt.BoundsMax, worldMax, sizeof(evt.BoundsMax));
        evt.ModificationMask = modMask;
        st.BusService->PublishPluginEvent(
            st.BusService->User, st.Owner, data.SceneId,
            Kite::SDK::Contracts::kTerrainModifiedEventTopic, &evt, sizeof(evt));
    }
}

void* TerrainComponentCreate(void*, Kite::SDK::EntityRef entity, const char* bytes, std::uint32_t count) {
    auto& st = RuntimeState();
    try {
        auto value = std::make_unique<Data>();
        if (count && (!bytes || !value->Read(std::string(bytes, count)))) return nullptr;
        value->SceneId = entity.Scene;
        value->EntityId = entity.Entity;
        if (value->WorldGridConfig.Procedural.Enabled) {
            (void)GetOrCreateWorldGrid(*value);
        }
        if (value->EnableStreaming) {
            value->EnsureRuntimeStorage(false);
            Data* raw = value.release();
            TrackInstance(entity, raw);
            (void)GetOrCreateStreamPager(*raw);
            return raw;
        }
        if (!value->DataPath.empty() && st.AssetIOService) {
            if (KiteTerrain::TerrainContainer::LoadFromVfs(value->DataPath.c_str(), st.AssetIOService, st.Owner, *value)) {
                value->HasUnbakedRuntimeEdits = false;
            }
        }
        value->EnsureRuntimeStorage(false);
        Data* raw = value.release();
        TrackInstance(entity, raw);
        SyncTerrainVisualRepresentation(*raw, true);
        return raw;
    } catch (...) {
        return nullptr;
    }
}

void TerrainComponentDestroy(void*, void* value) {
    auto& st = RuntimeState();
    Data* data = static_cast<Data*>(value);
    if (data) {
        if (auto it = st.StreamPagers.find(data); it != st.StreamPagers.end()) {
            it->second->Shutdown(st.ProcGeoService, st.SimScaleService, st.Owner, *data, MakeStreamingEvictCallback(*data));
            st.StreamPagers.erase(it);
        }
        DestroyHeightfieldAtlas(*data);
        st.WorldGrids.erase(data);
        KiteTerrain::TerrainPhysics::DestroyPhysicsHandles(st.PhysicsService, st.Owner, *data);
        KiteTerrain::TerrainMeshBuilder::DestroyRenderHandles(st.ProcGeoService, st.Owner, *data);
    }
    UntrackInstance(data);
    delete data;
}

bool TerrainComponentSerialize(void*, const void* value, Kite::SDK::TextSink sink, void* user) {
    try {
        if (!value || !sink) return false;
        auto text = static_cast<const Data*>(value)->Write();
        return !text.empty() && sink(user, text.data(), static_cast<std::uint32_t>(text.size()));
    } catch (...) {
        return false;
    }
}

void* TerrainComponentClone(void*, const void* value, Kite::SDK::EntityRef entity, const Kite::SDK::EntityRemap*, std::uint32_t) {
    auto& st = RuntimeState();
    try {
        if (!value) return nullptr;
        auto copy = std::make_unique<Data>(*static_cast<const Data*>(value));
        if (copy->Heights.empty()) copy->EnsureRuntimeStorage(false);
        copy->SceneId = entity.Scene;
        copy->EntityId = entity.Entity;
        copy->Running = false;
        copy->CookedPhysicsBodyId = 0u;
        copy->TerrainClipmapId = 0u;
        copy->HeightfieldAtlasTexId = 0u;
        copy->HoleMaskTexId = 0u;
        copy->ClipmapSplat0TexId = 0u;
        copy->ClipmapSplat1TexId = 0u;
        copy->HeightfieldAtlasDirty = true;
        copy->AlbedoArrayTexId = 0u;
        copy->NormalArrayTexId = 0u;
        copy->ORMArrayTexId = 0u;
        copy->Splat0ArrayTexId = 0u;
        copy->Splat1ArrayTexId = 0u;
        copy->SplatPool.Reset();
        for (auto& c : copy->Chunks) {
            c.RenderProxyId = 0u; c.PhysicsBodyId = 0u; c.PhysicsIsMesh = false; c.PhysicsHasHoles = false; c.DirtyFlags = 0x3Fu;
        }
        Data* raw = copy.release();
        TrackInstance(entity, raw);
        SyncTerrainVisualRepresentation(*raw, true);
        return raw;
    } catch (...) {
        return nullptr;
    }
}

void TerrainComponentStart(void*, void* value, Kite::SDK::EntityRef entity) {
    auto& st = RuntimeState();
    auto* data = static_cast<Data*>(value);
    data->Running = true;
    data->SceneId = entity.Scene;
    data->EntityId = entity.Entity;
    if (data->RenderMode == KiteTerrain::TerrainRenderMode::GPUHeightfieldClipmap || data->ClipmapConfig.Enabled) {
        SyncTerrainVisualRepresentation(*data, true);
        if (!data->Heights.empty()) {
            KiteTerrain::TerrainPhysics::SyncChunkPhysicsBodies(st.Services, st.PhysicsService, st.Owner, *data, true);
        }
        return;
    }
    if (data->EnableStreaming) {
        auto* pager = GetOrCreateStreamPager(*data);
        pager->SyncHlodVisibility(st.ProcGeoService, st.Owner, *data);
        if (st.SimScaleService && st.SimScaleService->GetPrimaryObserverPosition &&
            st.SimScaleService->StructSize >= sizeof(Kite::SDK::SimulationScaleService)) {
            float obs3[3]{};
            std::uint8_t hasObs = 0u;
            if (st.SimScaleService->GetPrimaryObserverPosition(
                    st.SimScaleService->User, st.Owner, data->SceneId, obs3, &hasObs) == Kite::SDK::SimulationScaleStatus::Ok &&
                hasObs != 0u) {
                Kite::SDK::Transform xf{{0, 0, 0}, {1, 0, 0, 0}, {1, 1, 1}};
                if (st.Services && st.Services->GetTransform) {
                    (void)st.Services->GetTransform(st.Services->User, st.Owner, entity, &xf);
                }
                pager->Tick(st.Services, st.ProcGeoService, st.SimScaleService, st.AssetIOService, st.Owner, *data, xf, obs3,
                            MakeStreamingMountCallback(*data), MakeStreamingEvictCallback(*data));
            }
        }
        return;
    }
    KiteTerrain::TerrainMeshBuilder::SyncChunkMeshesAndMaterials(
        st.Services, st.ProcGeoService, st.Owner, *data, false, st.AssetIOService);
    KiteTerrain::TerrainPhysics::SyncChunkPhysicsBodies(st.Services, st.PhysicsService, st.Owner, *data, true);
}

void TerrainComponentStop(void*, void* value, Kite::SDK::EntityRef) {
    auto& st = RuntimeState();
    auto* data = static_cast<Data*>(value);
    data->Running = false;
    if (auto it = st.StreamPagers.find(data); it != st.StreamPagers.end()) {
        it->second->Shutdown(st.ProcGeoService, st.SimScaleService, st.Owner, *data, MakeStreamingEvictCallback(*data));
    }
    KiteTerrain::TerrainPhysics::DestroyPhysicsHandles(st.PhysicsService, st.Owner, *data);
}

void TerrainComponentUpdate(void*, void* value, Kite::SDK::EntityRef entity, Kite::SDK::Phase phase, float) {
    auto& st = RuntimeState();
    if (!st.Services || !value || phase != Kite::SDK::Phase::Late) return;
    auto& data = *static_cast<Data*>(value);
    if (!data.Running || !data.Valid() || data.EnableStreaming || data.Heights.empty()) return;
    KiteTerrain::TerrainMeshBuilder::SyncChunkMeshesAndMaterials(
        st.Services, st.ProcGeoService, st.Owner, data, false, st.AssetIOService);
    KiteTerrain::TerrainPhysics::SyncChunkPhysicsBodies(st.Services, st.PhysicsService, st.Owner, data, false);
    Kite::SDK::Transform transform{};
    if (!st.Services->GetTransform(st.Services->User, st.Owner, entity, &transform)) return;
    const auto stride = std::max(1u, std::max(data.Width, data.Depth) / 16u);
    const auto point = [&](unsigned x, unsigned z, float* p) {
        p[0] = x * data.Spacing;
        p[1] = data.Elevation + data.Heights[std::size_t(z) * data.Width + x];
        p[2] = z * data.Spacing;
    };
    const float color[]{0.3f, 1.f, 0.2f, 1.f};
    for (unsigned z = 0; z < data.Depth; z += stride) {
        for (unsigned x = 0; x < data.Width; x += stride) {
            float a[3], b[3], from[3], to[3];
            point(x, z, a);
            if (x + stride < data.Width) {
                point(x + stride, z, b); TransformPoint(transform, a, from); TransformPoint(transform, b, to);
                st.Services->DebugLine(st.Services->User, st.Owner, entity.Scene, from, to, color);
            }
            if (z + stride < data.Depth) {
                point(x, z + stride, b); TransformPoint(transform, a, from); TransformPoint(transform, b, to);
                st.Services->DebugLine(st.Services->User, st.Owner, entity.Scene, from, to, color);
            }
        }
    }
}

void ApplySplineRefreshAcrossScene(std::uint64_t sceneId, std::uint64_t splineId) {
    auto& st = RuntimeState();
    if (sceneId == 0u || splineId == 0u) return;
    std::vector<Data*> matchingTerrains;
    {
        std::lock_guard<std::mutex> lock(st.InstancesMutex);
        for (const auto& entry : st.TrackedInstances) {
            if (entry.Entity.Scene == sceneId && entry.Instance && entry.Instance->Valid()) {
                matchingTerrains.push_back(entry.Instance);
            }
        }
    }
    for (Data* terrain : matchingTerrains) {
        float localMin[3]{0.0f, 0.0f, 0.0f}, localMax[3]{0.0f, 0.0f, 0.0f};
        std::uint32_t modMask = 0u;
        if (KiteTerrain::TerrainSplineCarver::RefreshLinkedSplineLayer(
                st.Services, st.BusService, st.Owner, *terrain, splineId, localMin, localMax, modMask)) {
            KiteTerrain::TerrainMeshBuilder::SyncChunkMeshesAndMaterials(
                st.Services, st.ProcGeoService, st.Owner, *terrain, false, st.AssetIOService);
            if (terrain->Running) {
                KiteTerrain::TerrainPhysics::SyncChunkPhysicsBodies(st.Services, st.PhysicsService, st.Owner, *terrain, false);
            }
            NotifyTerrainModified(*terrain, localMin, localMax, modMask);
        }
    }
}

std::uint32_t FlushPendingSplineRefreshes(std::uint64_t sceneId, bool forceImmediate) {
    auto& st = RuntimeState();
    if (st.SplineRefreshTracks.empty()) return 0u;
    const auto now = std::chrono::steady_clock::now();
    const auto debounceDur = std::chrono::duration<float>(std::max(0.0f, st.SplineRefreshDebounceSec));
    std::vector<std::pair<std::uint64_t, std::uint64_t>> toFlush;
    for (auto& [key, track] : st.SplineRefreshTracks) {
        (void)key;
        if (!track.Pending) continue;
        if (sceneId != 0u && track.SceneId != sceneId) continue;
        if (forceImmediate || !track.HasRefreshedOnce || (now - track.LastRefresh) >= debounceDur) {
            track.Pending = false;
            track.HasRefreshedOnce = true;
            track.LastRefresh = now;
            toFlush.emplace_back(track.SceneId, track.SplineId);
        }
    }
    for (const auto& [sId, spId] : toFlush) {
        ApplySplineRefreshAcrossScene(sId, spId);
        ++st.SplineRefreshExecutedCount;
    }
    return static_cast<std::uint32_t>(toFlush.size());
}

std::uint32_t SyncLinkedSplineTransforms(Data& terrain) {
    auto& st = RuntimeState();
    if (!st.Services || !st.Services->GetTransform || terrain.SceneId == 0u || terrain.EntityId == 0u) {
        return 0u;
    }
    bool anySplineCarveLayer = false;
    for (const auto& l : terrain.LayerStack.EditLayers) {
        if (l.Kind == KiteTerrain::TerrainEditLayerKind::SplineCarve && l.LinkedSplineUUID != 0u && !l.IsLocked()) {
            anySplineCarveLayer = true;
            break;
        }
    }
    if (!anySplineCarveLayer) return 0u;

    Kite::SDK::Transform tXf{{0, 0, 0}, {1, 0, 0, 0}, {1, 1, 1}};
    if (!st.Services->GetTransform(st.Services->User, st.Owner, {terrain.SceneId, terrain.EntityId}, &tXf)) {
        return 0u;
    }
    std::array<float, 10> tCur{};
    EncodeTransform10(tXf, tCur);

    std::vector<std::uint64_t> dirtySplines;
    for (auto& l : terrain.LayerStack.EditLayers) {
        if (l.Kind != KiteTerrain::TerrainEditLayerKind::SplineCarve || l.LinkedSplineUUID == 0u || l.IsLocked()) {
            continue;
        }
        bool changed = false;
        if (!l.HasLastTerrainTransform) {
            l.HasLastTerrainTransform = true;
            l.LastTerrainTransform = tCur;
        } else if (TransformsDiffer10(tCur, l.LastTerrainTransform)) {
            changed = true;
            l.LastTerrainTransform = tCur;
        }
        Kite::SDK::Transform sXf{{0, 0, 0}, {1, 0, 0, 0}, {1, 1, 1}};
        if (st.Services->GetTransform(st.Services->User, st.Owner, {terrain.SceneId, l.LinkedSplineUUID}, &sXf)) {
            std::array<float, 10> sCur{};
            EncodeTransform10(sXf, sCur);
            if (!l.HasLastSplineTransform) {
                l.HasLastSplineTransform = true;
                l.LastSplineTransform = sCur;
            } else if (TransformsDiffer10(sCur, l.LastSplineTransform)) {
                changed = true;
                l.LastSplineTransform = sCur;
            }
        }
        if (changed) {
            dirtySplines.push_back(l.LinkedSplineUUID);
        }
    }
    for (std::uint64_t spId : dirtySplines) {
        float localMin[3]{0.0f, 0.0f, 0.0f}, localMax[3]{0.0f, 0.0f, 0.0f};
        std::uint32_t modMask = 0u;
        if (KiteTerrain::TerrainSplineCarver::RefreshLinkedSplineLayer(
                st.Services, st.BusService, st.Owner, terrain, spId, localMin, localMax, modMask)) {
            SyncTerrainVisualRepresentation(terrain, false, localMin, localMax);
            if (terrain.Running) {
                KiteTerrain::TerrainPhysics::SyncChunkPhysicsBodies(st.Services, st.PhysicsService, st.Owner, terrain, false);
            }
            NotifyTerrainModified(terrain, localMin, localMax, modMask);
        }
    }
    return static_cast<std::uint32_t>(dirtySplines.size());
}

void TerrainComponentUpdateBatch(void*, void* const* instances, const Kite::SDK::EntityRef* entities,
                                 std::uint32_t count, Kite::SDK::Phase phase, float) {
    auto& st = RuntimeState();
    if (!st.Services || !instances || !entities || count == 0u || phase != Kite::SDK::Phase::Late) return;
    st.ScratchTransforms.resize(count);
    st.Services->BatchGetTransforms(st.Services->User, st.Owner, entities, st.ScratchTransforms.data(), count);
    const std::uint32_t dbgMask = st.DebugOverlayChannelMask;
    if (dbgMask != 0u) {
        st.ScratchLines.clear();
        st.ScratchChunkBoundLines.clear();
        st.ScratchLodColorLines.clear();
        st.ScratchSlopeLines.clear();
        st.ScratchPartitionCellLines.clear();
        st.ScratchStreamingRingLines.clear();
    }
    std::uint64_t currentScene = 0u;

    auto flushScene = [&]() {
        if (currentScene == 0u || dbgMask == 0u) return;
        auto submit = [&](const char* ch, std::vector<Kite::SDK::DebugLineDesc>& lines) {
            if (!lines.empty()) {
                st.Services->SubmitDebugLines(st.Services->User, st.Owner, currentScene, ch, lines.data(), static_cast<std::uint32_t>(lines.size()));
                lines.clear();
            }
        };
        submit("Terrain", st.ScratchLines);
        submit("TerrainChunkBounds", st.ScratchChunkBoundLines);
        submit("TerrainLODColors", st.ScratchLodColorLines);
        submit("TerrainSlopeHeatmap", st.ScratchSlopeLines);
        submit("WorldPartitionCells", st.ScratchPartitionCellLines);
        submit("StreamingRings", st.ScratchStreamingRingLines);
    };
    auto pushColored = [&](std::vector<Kite::SDK::DebugLineDesc>& dst, const Kite::SDK::Transform& t,
                           const float* a, const float* b, float r, float g, float bl) {
        Kite::SDK::DebugLineDesc desc{};
        TransformPoint(t, a, desc.From);
        TransformPoint(t, b, desc.To);
        desc.Color[0] = r; desc.Color[1] = g; desc.Color[2] = bl; desc.Color[3] = 1.f;
        desc.DepthTest = 1u;
        dst.push_back(desc);
    };

    for (std::uint32_t idx = 0u; idx < count; ++idx) {
        auto* data = static_cast<Data*>(instances[idx]);
        if (!data || !data->Running || !data->Valid()) continue;
        const std::uint64_t sceneId = entities[idx].Scene;
        if (sceneId == 0u) continue;
        if (sceneId != currentScene) {
            flushScene();
            currentScene = sceneId;
            (void)FlushPendingSplineRefreshes(currentScene, false);
        }
        (void)SyncLinkedSplineTransforms(*data);
        const Kite::SDK::Transform& t = st.ScratchTransforms[idx];
        float obs3[3]{
            t.Position[0] + 0.5f * static_cast<float>(data->Width - 1u) * data->Spacing * t.Scale[0],
            data->Elevation,
            t.Position[2] + 0.5f * static_cast<float>(data->Depth - 1u) * data->Spacing * t.Scale[2]
        };
        if (st.SimScaleService && st.SimScaleService->GetPrimaryObserverPosition &&
            st.SimScaleService->StructSize >= sizeof(Kite::SDK::SimulationScaleService)) {
            float queried[3]{};
            std::uint8_t hasObs = 0u;
            if (st.SimScaleService->GetPrimaryObserverPosition(
                    st.SimScaleService->User, st.Owner, sceneId, queried, &hasObs) == Kite::SDK::SimulationScaleStatus::Ok &&
                hasObs != 0u) {
                obs3[0] = queried[0]; obs3[1] = queried[1]; obs3[2] = queried[2];
            }
        }
        if (data->RenderMode == KiteTerrain::TerrainRenderMode::GPUHeightfieldClipmap || data->ClipmapConfig.Enabled) {
            auto* atlas = GetOrCreateHeightfieldAtlas(*data);
            const double obsD[3]{static_cast<double>(obs3[0]), static_cast<double>(obs3[1]), static_cast<double>(obs3[2])};
            const bool dirtyRender = data->HeightfieldAtlasDirty;
            if (dirtyRender) {
                atlas->MarkAllDirty();
            }
            (void)atlas->Sync(st.Services, st.ProcGeoService, st.AssetIOService, st.Owner, *data, FindWorldGrid(data), t, obsD, false);
            const double obsXZ[2]{ obsD[0], obsD[2] };
            st.DeformCoupling.FlushSceneFrame(
                st.ProcGeoService, st.Owner, sceneId, obsXZ, data->ClipmapConfig.DeformGridMeters);
            for (auto& c : data->Chunks) c.DirtyFlags &= ~0x7u;
            if (!data->Heights.empty()) {
                KiteTerrain::TerrainPhysics::SyncChunkPhysicsBodies(st.Services, st.PhysicsService, st.Owner, *data, false);
            }
            if ((dbgMask & 0x1Fu) != 0u) {
                BuildTerrainDebugOverlayLines(
                    *data, t, obs3, dbgMask & 0x1Fu, st.ScratchChunkBoundLines, st.ScratchLodColorLines,
                    st.ScratchSlopeLines, st.ScratchPartitionCellLines, st.ScratchStreamingRingLines);
            }
            continue;
        }
        if (data->EnableStreaming) {
            auto* pager = GetOrCreateStreamPager(*data);
            pager->Tick(st.Services, st.ProcGeoService, st.SimScaleService, st.AssetIOService, st.Owner, *data, t, obs3,
                        MakeStreamingMountCallback(*data), MakeStreamingEvictCallback(*data));
            if ((dbgMask & 0x18u) != 0u) {
                BuildTerrainDebugOverlayLines(
                    *data, t, obs3, dbgMask & 0x18u, st.ScratchChunkBoundLines, st.ScratchLodColorLines,
                    st.ScratchSlopeLines, st.ScratchPartitionCellLines, st.ScratchStreamingRingLines);
            }
            continue;
        }
        KiteTerrain::TerrainMeshBuilder::SyncChunkMeshesAndMaterials(
            st.Services, st.ProcGeoService, st.Owner, *data, false, st.AssetIOService);
        KiteTerrain::TerrainPhysics::SyncChunkPhysicsBodies(st.Services, st.PhysicsService, st.Owner, *data, false);
        if (data->Heights.empty() || dbgMask == 0u) continue;

        if ((dbgMask & 0x20u) != 0u) {
            const auto stride = std::max(1u, std::max(data->Width, data->Depth) / 16u);
            const auto point = [&](unsigned x, unsigned z, float* p) {
                p[0] = x * data->Spacing;
                p[1] = data->Elevation + data->Heights[std::size_t(z) * data->Width + x];
                p[2] = z * data->Spacing;
            };
            for (unsigned z = 0; z < data->Depth; z += stride) {
                for (unsigned x = 0; x < data->Width; x += stride) {
                    float a[3], b[3]; point(x, z, a);
                    if (x + stride < data->Width) { point(x + stride, z, b); pushColored(st.ScratchLines, t, a, b, 0.3f, 1.f, 0.2f); }
                    if (z + stride < data->Depth) { point(x, z + stride, b); pushColored(st.ScratchLines, t, a, b, 0.3f, 1.f, 0.2f); }
                }
            }
        }
        if ((dbgMask & 0x0Fu) != 0u) {
            BuildTerrainDebugOverlayLines(
                *data, t, obs3, dbgMask & 0x0Fu, st.ScratchChunkBoundLines, st.ScratchLodColorLines,
                st.ScratchSlopeLines, st.ScratchPartitionCellLines, st.ScratchStreamingRingLines);
        }
    }
    flushScene();
}

void OnSplineModifiedEvent(void*, std::uint64_t sceneId, const char*, const void* payload, std::uint32_t payloadSize) {
    auto& st = RuntimeState();
    if (!payload || payloadSize < sizeof(Kite::SDK::Contracts::SplineModifiedEventV1) || sceneId == 0u) return;
    Kite::SDK::Contracts::SplineModifiedEventV1 ev{};
    std::memcpy(&ev, payload, sizeof(ev));
    if (ev.EntityId == 0u || ev.SceneId != sceneId) return;

    bool anyLinked = false;
    {
        std::lock_guard<std::mutex> lock(st.InstancesMutex);
        for (const auto& entry : st.TrackedInstances) {
            if (entry.Entity.Scene == sceneId && entry.Instance && entry.Instance->Valid() &&
                entry.Instance->LayerStack.FindLayerBySpline(ev.EntityId) != nullptr) {
                anyLinked = true;
                break;
            }
        }
    }
    if (!anyLinked) return;

    const std::uint64_t trackKey = ev.EntityId ^ (sceneId * 0x9e3779b97f4a7c15ull);
    auto& track = st.SplineRefreshTracks[trackKey];
    track.SceneId = sceneId;
    track.SplineId = ev.EntityId;

    const auto now = std::chrono::steady_clock::now();
    const auto debounceDur = std::chrono::duration<float>(std::max(0.0f, st.SplineRefreshDebounceSec));
    const bool deleted = !IsSplineOrJunctionAlive(st, sceneId, ev.EntityId);
    if (deleted || !track.HasRefreshedOnce || st.SplineRefreshDebounceSec <= 0.0f ||
        (now - track.LastRefresh) >= debounceDur) {
        ApplySplineRefreshAcrossScene(sceneId, ev.EntityId);
        if (deleted) {
            st.SplineRefreshTracks.erase(trackKey);
        } else {
            track.HasRefreshedOnce = true;
            track.LastRefresh = now;
            track.Pending = false;
        }
        ++st.SplineRefreshExecutedCount;
        return;
    }

    track.Pending = true;
    ++st.SplineRefreshCoalescedCount;
}

void OnTerrainDeformEvent(void*, std::uint64_t sceneId, const char*, const void* payload, std::uint32_t payloadSize) {
    auto& st = RuntimeState();
    if (!payload || payloadSize < sizeof(Kite::SDK::Contracts::TerrainDeformEventV1)) return;
    Kite::SDK::Contracts::TerrainDeformEventV1 ev{};
    std::memcpy(&ev, payload, sizeof(ev));
    const std::uint64_t sid = (ev.SceneId != 0ull) ? ev.SceneId : sceneId;
    if (sid == 0ull) return;
    Data* terrain = nullptr;
    {
        std::lock_guard<std::mutex> lock(st.InstancesMutex);
        for (const auto& entry : st.TrackedInstances) {
            if (entry.Entity.Scene == sid && entry.Instance && entry.Instance->Valid()) {
                terrain = entry.Instance;
                break;
            }
        }
    }
    Kite::SDK::TerrainDeformStampPOD pod{};
    pod.StructSize = sizeof(pod);
    pod.Version = Kite::SDK::Version;
    std::copy_n(ev.WorldPositionD, 3, pod.WorldPositionD);
    std::copy_n(ev.PrevWorldPositionD, 3, pod.PrevWorldPositionD);
    pod.RadiusMeters = ev.RadiusMeters;
    pod.DepthDeltaMeters = ev.DepthDeltaMeters;
    pod.RimHeightMeters = ev.RimHeightMeters;
    pod.ScorchOrMudFactor = ev.ScorchOrMudFactor;
    pod.Kind = static_cast<Kite::SDK::TerrainDeformStampKindPOD>(ev.Kind);
    pod.Flags = ev.Flags;
    st.DeformCoupling.EnqueueStamp(
        st.Services, st.ProcGeoService, st.BusService, st.Owner, sid,
        terrain, FindWorldGrid(terrain), pod, true);
}

void OnErosionCompletedMainThread(std::uint64_t sceneId, std::uint64_t entityId, const KiteTerrain::TerrainErosionOutput& output) {
    auto& st = RuntimeState();
    Data* found = nullptr;
    {
        std::lock_guard<std::mutex> lock(st.InstancesMutex);
        for (const auto& entry : st.TrackedInstances) {
            if (entry.Entity.Scene == sceneId && entry.Entity.Entity == entityId && entry.Instance) {
                found = entry.Instance;
                break;
            }
        }
    }
    if (!found) return;
    found->ErosionPending = false;
    if (output.HeightDeltas.empty()) return;

    found->EnsureRuntimeStorage(false);
    found->LayerStack.EnsureBaseCaptured(*found);
    found->LayerStack.EnsureBaseSplatsCaptured(*found);

    auto undoPair = std::make_unique<KiteTerrain::TerrainErosionUndoPair>();
    undoPair->Before.Stack = found->LayerStack;
    undoPair->Before.Stack.EditBatchDepth = 0u;
    undoPair->Before.Stack.BatchDirtyChunks.clear();
    undoPair->Before.ErosionFlowMask = found->ErosionFlowMask;
    undoPair->Before.ErosionDepositionMask = found->ErosionDepositionMask;

    float localMin[3]{0.0f, 0.0f, 0.0f}, localMax[3]{0.0f, 0.0f, 0.0f};
    if (KiteTerrain::TerrainErosion::ApplyOutputToTerrain(*found, output, localMin, localMax)) {
        undoPair->After.Stack = found->LayerStack;
        undoPair->After.Stack.EditBatchDepth = 0u;
        undoPair->After.Stack.BatchDirtyChunks.clear();
        undoPair->After.ErosionFlowMask = found->ErosionFlowMask;
        undoPair->After.ErosionDepositionMask = found->ErosionDepositionMask;
        st.PendingErosionUndo[found] = std::move(undoPair);

        SyncTerrainVisualRepresentation(*found, false, localMin, localMax);
        if (found->Running) {
            KiteTerrain::TerrainPhysics::SyncChunkPhysicsBodies(st.Services, st.PhysicsService, st.Owner, *found, false);
        }
        NotifyTerrainModified(*found, localMin, localMax, 0x3u);
    }
}

} // namespace KiteTerrain::detail

#if defined(KITE_PLUGIN_DESCRIPTOR) && defined(KITE_PLUGIN_ID) && defined(KITE_PLUGIN_MODULE_NAME)
KITE_PLUGIN_DESCRIPTOR(KITE_PLUGIN_ID, KITE_PLUGIN_MODULE_NAME)
#endif

KITE_PLUGIN_EXPORT bool kite_plugin_start(const Kite::PluginRuntime::PluginHostApi* host) noexcept {
    using namespace KiteTerrain::detail;
    try {
        if (!host || host->struct_size != sizeof(*host) ||
            host->abi_version != Kite::PluginRuntime::kPluginAbiVersion || !host->get_service) {
            return false;
        }
        auto& st = RuntimeState();
        st.Services = static_cast<const Kite::SDK::RuntimeServices*>(
            host->get_service(host->user_data, Kite::SDK::RuntimeService, sizeof(Kite::SDK::RuntimeServices)));
        if (!st.Services || st.Services != KiteRuntimeHost_GetV1()) return false;
        st.Owner = host->owner_id;
        st.ProcGeoService = static_cast<const Kite::SDK::ProceduralGeometryService*>(
            host->get_service(host->user_data, Kite::SDK::ProceduralGeometryServiceId, sizeof(Kite::SDK::ProceduralGeometryService)));
        st.PhysicsService = static_cast<const Kite::SDK::PhysicsService*>(
            host->get_service(host->user_data, Kite::SDK::PhysicsServiceId, sizeof(Kite::SDK::PhysicsService)));
        st.AssetIOService = static_cast<const Kite::SDK::AssetIOService*>(
            host->get_service(host->user_data, Kite::SDK::AssetIOServiceId, sizeof(Kite::SDK::AssetIOService)));
        st.SimScaleService = static_cast<const Kite::SDK::SimulationScaleService*>(
            host->get_service(host->user_data, Kite::SDK::SimulationScaleServiceId, sizeof(Kite::SDK::SimulationScaleService)));

        Kite::SDK::ComponentType type{};
        type.StructSize = sizeof(type);
        type.TypeId = "kite.terrain/Terrain";
        type.Schema = 2;
        type.Required = true;
        type.Create = &TerrainComponentCreate;
        type.Destroy = &TerrainComponentDestroy;
        type.Serialize = &TerrainComponentSerialize;
        type.Clone = &TerrainComponentClone;
        type.Start = &TerrainComponentStart;
        type.Stop = &TerrainComponentStop;
        type.Update = &TerrainComponentUpdate;
        type.UpdateBatch = &TerrainComponentUpdateBatch;
        if (!st.Services->RegisterComponent(st.Services->User, st.Owner, &type)) return false;

        st.NavService = static_cast<const Kite::SDK::NavigationService*>(
            host->get_service(host->user_data, Kite::SDK::NavigationServiceId, sizeof(Kite::SDK::NavigationService)));
        if (st.NavService && st.NavService->RegisterWalkableGeometryProvider) {
            st.NavService->RegisterWalkableGeometryProvider(
                st.NavService->User, st.Owner, kTerrainWalkableProviderId, &EmitWalkableGeometry, nullptr);
        }

        st.WorldQueryService = static_cast<const Kite::SDK::WorldQueryService*>(
            host->get_service(host->user_data, Kite::SDK::WorldQueryServiceId, sizeof(Kite::SDK::WorldQueryService)));
        if (st.WorldQueryService) {
            if (st.WorldQueryService->RegisterTerrainSurfaceProvider) {
                st.WorldQueryService->RegisterTerrainSurfaceProvider(
                    st.WorldQueryService->User, st.Owner, kTerrainWorldQueryProviderId, &WorldQuerySampleTerrain, nullptr);
            }
            if (st.WorldQueryService->StructSize >= sizeof(Kite::SDK::WorldQueryService) &&
                st.WorldQueryService->RegisterTerrainSurfaceProviderD) {
                st.WorldQueryService->RegisterTerrainSurfaceProviderD(
                    st.WorldQueryService->User, st.Owner, kTerrainWorldQueryProviderId, &WorldQuerySampleTerrainD, nullptr);
            }
        }

        st.BusService = static_cast<const Kite::SDK::PluginBusService*>(
            host->get_service(host->user_data, Kite::SDK::PluginBusServiceId, sizeof(Kite::SDK::PluginBusService)));
        if (st.BusService && st.BusService->RegisterPluginInterface) {
            st.BusService->RegisterPluginInterface(
                st.BusService->User, st.Owner, Kite::SDK::Contracts::kTerrainSurfaceInterfaceV1,
                &g_TerrainSurfaceInterface, sizeof(g_TerrainSurfaceInterface));
            st.BusService->RegisterPluginInterface(
                st.BusService->User, st.Owner, Kite::SDK::Contracts::kTerrainFlowmapInterfaceV1,
                &g_TerrainFlowmapInterface, sizeof(g_TerrainFlowmapInterface));
            st.BusService->RegisterPluginInterface(
                st.BusService->User, st.Owner, Kite::SDK::Contracts::kTerrainBasinCarveInterfaceV1,
                &g_TerrainBasinCarveInterface, sizeof(g_TerrainBasinCarveInterface));
        }
        if (st.BusService && st.BusService->SubscribePluginEvent) {
            (void)st.BusService->SubscribePluginEvent(
                st.BusService->User, st.Owner, Kite::SDK::Contracts::kSplineModifiedEventTopic,
                &OnSplineModifiedEvent, nullptr, &st.SplineModifiedSubId);
            (void)st.BusService->SubscribePluginEvent(
                st.BusService->User, st.Owner, Kite::SDK::Contracts::kTerrainDeformEventTopic,
                &OnTerrainDeformEvent, nullptr, &st.TerrainDeformSubId);
        }
        return true;
    } catch (...) {
        return false;
    }
}

KITE_PLUGIN_EXPORT void kite_plugin_stop() noexcept {
    using namespace KiteTerrain::detail;
    auto& st = RuntimeState();
    if (st.BusService && st.BusService->UnsubscribePluginEvent && st.SplineModifiedSubId != 0u && st.Owner != 0u) {
        st.BusService->UnsubscribePluginEvent(st.BusService->User, st.Owner, st.SplineModifiedSubId);
        st.SplineModifiedSubId = 0u;
    }
    if (st.BusService && st.BusService->UnsubscribePluginEvent && st.TerrainDeformSubId != 0u && st.Owner != 0u) {
        st.BusService->UnsubscribePluginEvent(st.BusService->User, st.Owner, st.TerrainDeformSubId);
        st.TerrainDeformSubId = 0u;
    }
    if (st.BusService && st.BusService->UnregisterPluginInterface && st.Owner != 0u) {
        st.BusService->UnregisterPluginInterface(st.BusService->User, st.Owner, Kite::SDK::Contracts::kTerrainBasinCarveInterfaceV1);
        st.BusService->UnregisterPluginInterface(st.BusService->User, st.Owner, Kite::SDK::Contracts::kTerrainFlowmapInterfaceV1);
        st.BusService->UnregisterPluginInterface(st.BusService->User, st.Owner, Kite::SDK::Contracts::kTerrainSurfaceInterfaceV1);
    }
    if (st.WorldQueryService && st.WorldQueryService->UnregisterTerrainSurfaceProvider && st.Owner != 0u) {
        st.WorldQueryService->UnregisterTerrainSurfaceProvider(st.WorldQueryService->User, st.Owner, kTerrainWorldQueryProviderId);
    }
    if (st.NavService && st.NavService->UnregisterWalkableGeometryProvider && st.Owner != 0u) {
        st.NavService->UnregisterWalkableGeometryProvider(st.NavService->User, st.Owner, kTerrainWalkableProviderId);
    }
    for (auto& [ptr, pager] : st.StreamPagers) {
        if (ptr && pager) {
            pager->Shutdown(st.ProcGeoService, st.SimScaleService, st.Owner, *ptr, MakeStreamingEvictCallback(*ptr));
        }
    }
    st.StreamPagers.clear();
    for (auto& [ptr, atlas] : st.HeightfieldAtlases) {
        if (ptr && atlas) {
            atlas->Destroy(st.ProcGeoService, st.Owner, *ptr);
        }
    }
    st.HeightfieldAtlases.clear();
    st.DeformCoupling.ClearAll();
    st.WorldGrids.clear();
    st.DebugOverlayChannelMask = 0u;
    st.PendingErosionUndo.clear();
    st.SplineRefreshTracks.clear();
    st.SplineRefreshExecutedCount = 0u;
    st.SplineRefreshCoalescedCount = 0u;
    {
        std::lock_guard<std::mutex> lock(st.InstancesMutex);
        for (auto& entry : st.TrackedInstances) {
            if (entry.Instance) {
                KiteTerrain::TerrainPhysics::DestroyPhysicsHandles(st.PhysicsService, st.Owner, *entry.Instance);
                KiteTerrain::TerrainMeshBuilder::DestroyRenderHandles(st.ProcGeoService, st.Owner, *entry.Instance);
            }
        }
        st.TrackedInstances.clear();
    }
    st.ScratchTransforms.clear();
    st.ScratchLines.clear();
    st.ScratchChunkBoundLines.clear();
    st.ScratchLodColorLines.clear();
    st.ScratchSlopeLines.clear();
    st.ScratchPartitionCellLines.clear();
    st.ScratchStreamingRingLines.clear();
    st.SimScaleService = nullptr;
    st.BusService = nullptr;
    st.WorldQueryService = nullptr;
    st.AssetIOService = nullptr;
    st.PhysicsService = nullptr;
    st.ProcGeoService = nullptr;
    st.NavService = nullptr;
    st.Services = nullptr;
    st.Owner = 0u;
}
