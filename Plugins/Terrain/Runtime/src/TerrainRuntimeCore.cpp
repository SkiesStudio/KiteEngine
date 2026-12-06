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

void AppendDebugCircleXZ(std::vector<Kite::SDK::DebugLineDesc>& dst,
                         float cx, float y, float cz, float radius,
                         float r, float g, float b) {
    constexpr int kSegs = 32;
    constexpr float kTwoPi = 6.28318530718f;
    for (int i = 0; i < kSegs; ++i) {
        const float a0 = (static_cast<float>(i) / static_cast<float>(kSegs)) * kTwoPi;
        const float a1 = (static_cast<float>(i + 1) / static_cast<float>(kSegs)) * kTwoPi;
        Kite::SDK::DebugLineDesc d{};
        d.From[0] = cx + std::cos(a0) * radius; d.From[1] = y; d.From[2] = cz + std::sin(a0) * radius;
        d.To[0]   = cx + std::cos(a1) * radius; d.To[1]   = y; d.To[2]   = cz + std::sin(a1) * radius;
        d.Color[0] = r; d.Color[1] = g; d.Color[2] = b; d.Color[3] = 1.0f;
        d.DepthTest = 1u;
        dst.push_back(d);
    }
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
            (void)KiteTerrain::TerrainContainer::LoadFromVfs(value->DataPath.c_str(), st.AssetIOService, st.Owner, *value);
        }
        value->EnsureRuntimeStorage(false);
        Data* raw = value.release();
        TrackInstance(entity, raw);
        KiteTerrain::TerrainMeshBuilder::SyncChunkMeshesAndMaterials(
            st.Services, st.ProcGeoService, st.Owner, *raw, true, st.AssetIOService);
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
        KiteTerrain::TerrainMeshBuilder::SyncChunkMeshesAndMaterials(
            st.Services, st.ProcGeoService, st.Owner, *raw, true, st.AssetIOService);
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

void TerrainComponentUpdateBatch(void*, void* const* instances, const Kite::SDK::EntityRef* entities,
                                 std::uint32_t count, Kite::SDK::Phase phase, float) {
    auto& st = RuntimeState();
    if (!st.Services || !instances || !entities || count == 0u || phase != Kite::SDK::Phase::Late) return;
    st.ScratchTransforms.resize(count);
    st.Services->BatchGetTransforms(st.Services->User, st.Owner, entities, st.ScratchTransforms.data(), count);
    st.ScratchLines.clear();
    st.ScratchChunkBoundLines.clear();
    st.ScratchLodColorLines.clear();
    st.ScratchSlopeLines.clear();
    st.ScratchStreamingRingLines.clear();
    std::uint64_t currentScene = 0u;

    auto flushScene = [&]() {
        if (currentScene == 0u) return;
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
        if (sceneId != currentScene) { flushScene(); currentScene = sceneId; }
        const Kite::SDK::Transform& t = st.ScratchTransforms[idx];
        if (data->EnableStreaming) {
            auto* pager = GetOrCreateStreamPager(*data);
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
            pager->Tick(st.Services, st.ProcGeoService, st.SimScaleService, st.AssetIOService, st.Owner, *data, t, obs3,
                        MakeStreamingMountCallback(*data), MakeStreamingEvictCallback(*data));
            const float ringY = t.Position[1] + data->Elevation + 2.0f;
            AppendDebugCircleXZ(st.ScratchStreamingRingLines, obs3[0], ringY, obs3[2], pager->GetConfig().StreamInRadius, 0.2f, 0.95f, 0.3f);
            AppendDebugCircleXZ(st.ScratchStreamingRingLines, obs3[0], ringY, obs3[2], pager->EffectiveStreamOutRadius(), 1.0f, 0.55f, 0.1f);
            continue;
        }
        KiteTerrain::TerrainMeshBuilder::SyncChunkMeshesAndMaterials(
            st.Services, st.ProcGeoService, st.Owner, *data, false, st.AssetIOService);
        KiteTerrain::TerrainPhysics::SyncChunkPhysicsBodies(st.Services, st.PhysicsService, st.Owner, *data, false);
        if (data->Heights.empty()) continue;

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
                if (x + 1u < data->Width && z + 1u < data->Depth) {
                    const float hx = (data->Heights[z * data->Width + (x + 1u)] - data->Heights[z * data->Width + x]) / std::max(1e-4f, data->Spacing);
                    const float hz = (data->Heights[(z + 1u) * data->Width + x] - data->Heights[z * data->Width + x]) / std::max(1e-4f, data->Spacing);
                    const float slopeNorm = std::min(1.0f, std::hypot(hx, hz));
                    const float top[3]{a[0], a[1] + 1.5f, a[2]};
                    pushColored(st.ScratchSlopeLines, t, a, top, slopeNorm, 1.0f - slopeNorm * 0.8f, 0.1f);
                }
            }
        }

        const std::uint32_t cxCount = data->ChunksX();
        const std::uint32_t czCount = data->ChunksZ();
        const std::uint32_t cStep = (data->ChunkSize > 1u) ? (data->ChunkSize - 1u) : 1u;
        for (std::uint32_t cz = 0u; cz < czCount; ++cz) {
            for (std::uint32_t cx = 0u; cx < cxCount; ++cx) {
                const float minX = static_cast<float>(cx * cStep) * data->Spacing;
                const float minZ = static_cast<float>(cz * cStep) * data->Spacing;
                const float maxX = static_cast<float>(std::min((cx + 1u) * cStep, data->Width - 1u)) * data->Spacing;
                const float maxZ = static_cast<float>(std::min((cz + 1u) * cStep, data->Depth - 1u)) * data->Spacing;
                const float yLo = data->Elevation + data->MinHeight;
                const float yHi = data->Elevation + data->MaxHeight;
                const float c0[3]{minX, yLo, minZ}, c1[3]{maxX, yLo, minZ}, c2[3]{maxX, yLo, maxZ}, c3[3]{minX, yLo, maxZ};
                const float u0[3]{minX, yHi, minZ}, u1[3]{maxX, yHi, minZ}, u2[3]{maxX, yHi, maxZ};
                pushColored(st.ScratchChunkBoundLines, t, c0, c1, 0.9f, 0.7f, 0.1f);
                pushColored(st.ScratchChunkBoundLines, t, c1, c2, 0.9f, 0.7f, 0.1f);
                pushColored(st.ScratchChunkBoundLines, t, c2, c3, 0.9f, 0.7f, 0.1f);
                pushColored(st.ScratchChunkBoundLines, t, c3, c0, 0.9f, 0.7f, 0.1f);
                pushColored(st.ScratchChunkBoundLines, t, c0, u0, 0.9f, 0.7f, 0.1f);
                pushColored(st.ScratchChunkBoundLines, t, c2, u2, 0.9f, 0.7f, 0.1f);
                const float rCol = ((cx + cz) % 2u == 0u) ? 0.2f : 0.9f;
                const float bCol = ((cx + cz) % 2u == 0u) ? 0.9f : 0.3f;
                pushColored(st.ScratchLodColorLines, t, u0, u1, rCol, 0.85f, bCol);
                pushColored(st.ScratchLodColorLines, t, u1, u2, rCol, 0.85f, bCol);
            }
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
                st.Services, st.BusService, st.Owner, *terrain, ev.EntityId, localMin, localMax, modMask)) {
            KiteTerrain::TerrainMeshBuilder::SyncChunkMeshesAndMaterials(
                st.Services, st.ProcGeoService, st.Owner, *terrain, false, st.AssetIOService);
            if (terrain->Running) {
                KiteTerrain::TerrainPhysics::SyncChunkPhysicsBodies(st.Services, st.PhysicsService, st.Owner, *terrain, false);
            }
            NotifyTerrainModified(*terrain, localMin, localMax, modMask);
        }
    }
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

        KiteTerrain::TerrainMeshBuilder::SyncChunkMeshesAndMaterials(
            st.Services, st.ProcGeoService, st.Owner, *found, false, st.AssetIOService);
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
        }
        if (st.BusService && st.BusService->SubscribePluginEvent) {
            (void)st.BusService->SubscribePluginEvent(
                st.BusService->User, st.Owner, Kite::SDK::Contracts::kSplineModifiedEventTopic,
                &OnSplineModifiedEvent, nullptr, &st.SplineModifiedSubId);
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
    if (st.BusService && st.BusService->UnregisterPluginInterface && st.Owner != 0u) {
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
    st.WorldGrids.clear();
    st.PendingErosionUndo.clear();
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
