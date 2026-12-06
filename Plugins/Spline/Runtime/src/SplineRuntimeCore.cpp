#include "SplineRuntimeInternal.hpp"
#include <algorithm>
#include <array>
#include <cstring>
#include <memory>

namespace KiteSpline::Runtime {

const Kite::SDK::RuntimeServices* Services = nullptr;
const Kite::SDK::PluginBusService* BusService = nullptr;
const Kite::SDK::ProceduralGeometryService* ProcGeoService = nullptr;
const Kite::SDK::PhysicsService* PhysicsService = nullptr;
const Kite::SDK::AssetIOService* AssetIOService = nullptr;
const Kite::SDK::WorldQueryService* WorldQueryService = nullptr;
const Kite::SDK::NavigationService* NavService = nullptr;
std::uint64_t Owner = 0u;

std::unordered_map<SceneEntityKey, Data*, SceneEntityKeyHash> SceneSplines;
std::unordered_map<SceneEntityKey, JunctionData*, SceneEntityKeyHash> SceneJunctions;
std::unordered_map<SceneEntityKey, WaterRibbonData*, SceneEntityKeyHash> SceneWaterRibbons;
SplineCacheStats CacheStats{};

namespace {

struct CachedTableEntry {
    std::uint64_t GeometryRevision = UINT64_MAX;
    bool GeometryDirty = true;
    std::uint64_t WorldTransformHash = 0u;
    bool HasWorldTable = false;
    bool HasLocalTable = false;
    KiteSpline::SplineArcLengthTable LocalTable;
    KiteSpline::SplineArcLengthTable WorldTable;
};

struct CachedSourceMesh {
    std::vector<Kite::SDK::ProceduralVertexPOD> Vertices;
    std::vector<std::uint32_t> Indices;
    float BoundsMin[3]{0.0f, 0.0f, 0.0f};
    float BoundsMax[3]{0.0f, 0.0f, 0.0f};
};

std::unordered_map<SceneEntityKey, CachedTableEntry, SceneEntityKeyHash> g_SplineTableCache;
std::unordered_map<std::string, CachedSourceMesh> g_SourceMeshCache;
std::vector<Kite::SDK::Transform> g_ScratchTransforms;
std::vector<Kite::SDK::Transform> g_FollowerTransforms;
std::vector<Kite::SDK::DebugLineDesc> g_ScratchLines;
std::vector<Kite::SDK::DebugLineDesc> g_ScratchFrameLines;
bool g_InsideTransformNotify = false;

void HashFloatBytes(std::uint64_t& h, float v) noexcept {
    const float canon = (v == 0.0f) ? 0.0f : v;
    std::uint32_t bits = 0u;
    std::memcpy(&bits, &canon, sizeof(bits));
    h ^= bits;
    h *= 1099511628211ull;
}

Kite::SDK::Transform GetEntityWorldTransform(std::uint64_t sceneId, std::uint64_t entityId) {
    Kite::SDK::Transform xf{};
    xf.Rotation[0] = 1.0f;
    xf.Scale[0] = xf.Scale[1] = xf.Scale[2] = 1.0f;
    if (Services && Services->GetTransform && sceneId != 0u && entityId != 0u) {
        (void)Services->GetTransform(Services->User, Owner, {sceneId, entityId}, &xf);
    }
    return xf;
}

const CachedSourceMesh* ReadCachedSourceMeshGeometry(const std::string& path) {
    if (path.empty() || !AssetIOService || !AssetIOService->ReadSourceMeshGeometry) return nullptr;
    if (const auto hit = g_SourceMeshCache.find(path); hit != g_SourceMeshCache.end()) {
        ++CacheStats.SourceMeshCacheHits;
        return &hit->second;
    }

    CachedSourceMesh loaded{};
    const auto ioStatus = AssetIOService->ReadSourceMeshGeometry(
        AssetIOService->User,
        Owner,
        path.c_str(),
        [](void* u, const Kite::SDK::ProceduralVertexPOD* verts, std::uint32_t count) -> bool {
            if (count > 0u && !verts) return false;
            static_cast<CachedSourceMesh*>(u)->Vertices.assign(verts, verts + count);
            return true;
        },
        [](void* u, const std::uint32_t* inds, std::uint32_t count) -> bool {
            if (count > 0u && !inds) return false;
            static_cast<CachedSourceMesh*>(u)->Indices.assign(inds, inds + count);
            return true;
        },
        loaded.BoundsMin,
        loaded.BoundsMax,
        &loaded);

    ++CacheStats.SourceMeshDiskReads;
    if (ioStatus != Kite::SDK::AssetIOStatus::Ok || loaded.Vertices.empty() || loaded.Indices.size() < 3u) {
        return nullptr;
    }
    auto [insertedIt, _] = g_SourceMeshCache.emplace(path, std::move(loaded));
    return &insertedIt->second;
}

void PublishSplineBoundsAndRelinkDependents(Data& spline) {
    if (spline.SceneId == 0u || spline.EntityId == 0u) return;

    float worldMin[3]{spline.CachedBoundsMin[0], spline.CachedBoundsMin[1], spline.CachedBoundsMin[2]};
    float worldMax[3]{spline.CachedBoundsMax[0], spline.CachedBoundsMax[1], spline.CachedBoundsMax[2]};
    if (const auto* worldTable = GetOrBuildWorldSplineTable(spline.SceneId, spline.EntityId)) {
        worldTable->ComputeBounds(worldMin, worldMax);
    }

    if (NavService && NavService->InvalidateWalkableBounds) {
        NavService->InvalidateWalkableBounds(NavService->User, Owner, spline.SceneId, worldMin, worldMax);
    }
    if (BusService && BusService->PublishPluginEvent) {
        Kite::SDK::Contracts::SplineModifiedEventV1 ev{};
        ev.StructSize = sizeof(ev);
        ev.Version = Kite::SDK::Version;
        ev.SceneId = spline.SceneId;
        ev.EntityId = spline.EntityId;
        std::memcpy(ev.BoundsMin, worldMin, sizeof(ev.BoundsMin));
        std::memcpy(ev.BoundsMax, worldMax, sizeof(ev.BoundsMax));
        BusService->PublishPluginEvent(
            BusService->User, Owner, spline.SceneId,
            Kite::SDK::Contracts::kSplineModifiedEventTopic, &ev, sizeof(ev));
    }

    std::vector<JunctionData*> linkedJunctions;
    for (const auto& [jKey, jPtr] : SceneJunctions) {
        if (jKey.SceneId == spline.SceneId && jPtr && jPtr->ReferencesSpline(spline.EntityId)) {
            linkedJunctions.push_back(jPtr);
        }
    }
    for (JunctionData* jPtr : linkedJunctions) {
        NotifyJunctionModifiedImpl(*jPtr);
    }

    for (const auto& [wKey, wPtr] : SceneWaterRibbons) {
        if (wKey.SceneId == spline.SceneId && wPtr &&
            (wPtr->TargetSplineEntityUUID == spline.EntityId ||
             (wPtr->TargetSplineEntityUUID == 0u && wPtr->EntityId == spline.EntityId))) {
            RebuildWaterRibbonPresentation(*wPtr);
        }
    }
    RelinkScattersForSpline(spline.SceneId, spline.EntityId);
}

void SyncProxySlotCount(std::uint64_t sceneId, std::vector<std::uint64_t>& ids, std::size_t targetCount) {
    if (!ProcGeoService) return;
    while (ids.size() > targetCount) {
        const std::uint64_t staleId = ids.back();
        ids.pop_back();
        if (staleId != 0u && ProcGeoService->DestroyMeshProxy && sceneId != 0u) {
            ProcGeoService->DestroyMeshProxy(ProcGeoService->User, Owner, sceneId, staleId);
        }
    }
    if (ids.size() < targetCount) {
        ids.resize(targetCount, 0u);
    }
}

void UploadProxyChain(std::uint64_t sceneId,
                      std::uint64_t entityId,
                      std::uint64_t& inOutProxyId,
                      const Kite::SDK::ProceduralMeshLODDescPOD* lods,
                      std::uint32_t lodCount,
                      const float boundsMin[3],
                      const float boundsMax[3],
                      const char* materialPath) {
    if (!ProcGeoService || lodCount == 0u || !lods) return;
    if (inOutProxyId == 0u && ProcGeoService->CreateMeshProxy) {
        Kite::SDK::ProceduralMeshProxyDescPOD desc{};
        desc.StructSize = sizeof(desc);
        desc.Version = Kite::SDK::Version;
        desc.AttachedEntity = {sceneId, entityId};
        desc.RotationWxyz[0] = 1.0f;
        desc.Scale[0] = desc.Scale[1] = desc.Scale[2] = 1.0f;
        std::memcpy(desc.LocalBoundsMin, boundsMin, sizeof(desc.LocalBoundsMin));
        std::memcpy(desc.LocalBoundsMax, boundsMax, sizeof(desc.LocalBoundsMax));
        desc.UseEntityTransform = 1u;
        desc.Visible = 1u;
        desc.CastsShadows = 1u;
        desc.MaterialPath = materialPath;
        ProcGeoService->CreateMeshProxy(ProcGeoService->User, Owner, sceneId, &desc, &inOutProxyId);
    }
    if (inOutProxyId != 0u) {
        if (lodCount == 1u && ProcGeoService->UpdateMeshProxy) {
            ProcGeoService->UpdateMeshProxy(ProcGeoService->User, Owner, sceneId, inOutProxyId, lods);
        } else if (ProcGeoService->SetProxyLODChain) {
            ProcGeoService->SetProxyLODChain(ProcGeoService->User, Owner, sceneId, inOutProxyId, lods, lodCount);
        }
        const float pos[3]{0.0f, 0.0f, 0.0f}, rot[4]{1.0f, 0.0f, 0.0f, 0.0f}, scl[3]{1.0f, 1.0f, 1.0f};
        ProcGeoService->SetProxyTransformAndBounds(
            ProcGeoService->User, Owner, sceneId, inOutProxyId, pos, rot, scl, boundsMin, boundsMax, true);
        ProcGeoService->SetProxyMaterialAndOverrides(
            ProcGeoService->User, Owner, sceneId, inOutProxyId, materialPath, nullptr, 0u, nullptr, 0u);
        ProcGeoService->SetProxyVisibility(ProcGeoService->User, Owner, sceneId, inOutProxyId, true, true);
    }
}

void RebuildSplineDeformer(Data& spline,
                           const KiteSpline::SplineArcLengthTable& localTable,
                           bool buildPhysicsIfReady) {
    const CachedSourceMesh* srcMesh = spline.DeformerMeshPath.empty()
        ? nullptr
        : ReadCachedSourceMeshGeometry(spline.DeformerMeshPath);

    if (!srcMesh || !ProcGeoService) {
        SyncProxySlotCount(spline.SceneId, spline.DeformerChunkProxyIds, 0u);
        spline.DeformerProxyId = 0u;
        if (PhysicsService && PhysicsService->DestroyPluginBody && spline.DeformerPhysicsBodyId != 0u) {
            PhysicsService->DestroyPluginBody(PhysicsService->User, Owner, spline.SceneId, spline.DeformerPhysicsBodyId);
            spline.DeformerPhysicsBodyId = 0u;
        }
        return;
    }

    const CachedSourceMesh* startCap = spline.DeformerStartCapMeshPath.empty()
        ? nullptr : ReadCachedSourceMeshGeometry(spline.DeformerStartCapMeshPath);
    const CachedSourceMesh* endCap = spline.DeformerEndCapMeshPath.empty()
        ? nullptr : ReadCachedSourceMeshGeometry(spline.DeformerEndCapMeshPath);

    KiteSpline::SplineMeshDeformOptions opts{};
    opts.CustomSpacing = spline.DeformerSpacing;
    opts.DeformAxis = spline.DeformerAxis;
    opts.ScaleToSplineWidth = spline.DeformerScaleToWidth;
    opts.LateralOffset = spline.DeformerLateralOffset;
    opts.VerticalOffset = spline.DeformerVerticalOffset;
    opts.RangeStart01 = spline.DeformerRangeStart;
    opts.RangeEnd01 = spline.DeformerRangeEnd;
    opts.ChunkLength = spline.ChunkLength;
    if (startCap) {
        opts.StartCapVertices = &startCap->Vertices;
        opts.StartCapIndices = &startCap->Indices;
        opts.StartCapBoundsMin3 = startCap->BoundsMin;
        opts.StartCapBoundsMax3 = startCap->BoundsMax;
    }
    if (endCap) {
        opts.EndCapVertices = &endCap->Vertices;
        opts.EndCapIndices = &endCap->Indices;
        opts.EndCapBoundsMin3 = endCap->BoundsMin;
        opts.EndCapBoundsMax3 = endCap->BoundsMax;
    }

    const KiteSpline::DeformedMeshResult deformed = KiteSpline::SplineMeshDeformer::DeformAlongSpline(
        localTable,
        srcMesh->Vertices,
        srcMesh->Indices,
        srcMesh->BoundsMin,
        srcMesh->BoundsMax,
        opts);
    if (deformed.Vertices.empty() || deformed.Indices.empty()) {
        SyncProxySlotCount(spline.SceneId, spline.DeformerChunkProxyIds, 0u);
        spline.DeformerProxyId = 0u;
        return;
    }

    const char* defMat = !spline.DeformerMaterialPath.empty()
        ? spline.DeformerMaterialPath.c_str()
        : (spline.MaterialPath.empty() ? nullptr : spline.MaterialPath.c_str());

    const std::size_t chunkCount = deformed.Chunks.empty() ? 1u : deformed.Chunks.size();
    SyncProxySlotCount(spline.SceneId, spline.DeformerChunkProxyIds, chunkCount);

    for (std::size_t ci = 0u; ci < chunkCount; ++ci) {
        Kite::SDK::ProceduralMeshLODDescPOD lod0{};
        lod0.StructSize = sizeof(lod0);
        lod0.Version = Kite::SDK::Version;
        lod0.MaxDistance = 250.0f;
        const float* bmin = deformed.LocalBoundsMin;
        const float* bmax = deformed.LocalBoundsMax;
        if (!deformed.Chunks.empty()) {
            const auto& ch = deformed.Chunks[ci];
            lod0.Vertices = ch.Vertices.data();
            lod0.VertexCount = static_cast<std::uint32_t>(ch.Vertices.size());
            lod0.Indices = ch.Indices.data();
            lod0.IndexCount = static_cast<std::uint32_t>(ch.Indices.size());
            bmin = ch.LocalBoundsMin;
            bmax = ch.LocalBoundsMax;
        } else {
            lod0.Vertices = deformed.Vertices.data();
            lod0.VertexCount = static_cast<std::uint32_t>(deformed.Vertices.size());
            lod0.Indices = deformed.Indices.data();
            lod0.IndexCount = static_cast<std::uint32_t>(deformed.Indices.size());
        }
        UploadProxyChain(spline.SceneId, spline.EntityId, spline.DeformerChunkProxyIds[ci],
                         &lod0, 1u, bmin, bmax, defMat);
    }
    spline.DeformerProxyId = spline.DeformerChunkProxyIds.empty() ? 0u : spline.DeformerChunkProxyIds[0];

    if (buildPhysicsIfReady && spline.GenerateCollider) {
        CreateOrReplaceStaticMeshCollider(
            spline.SceneId, spline.EntityId,
            deformed.PhysicsVerticesXYZ, deformed.PhysicsIndices, nullptr,
            spline.DeformerPhysicsBodyId);
    }
}

void AppendSplineFrameTriads(const KiteSpline::SplineArcLengthTable& table,
                             std::vector<Kite::SDK::DebugLineDesc>& out) {
    const float totalLen = table.TotalLength();
    if (totalLen <= 1e-4f) return;

    const float step = std::max(1.0f, totalLen / 16.0f);
    for (float d = 0.0f; d <= totalLen + 1e-3f; d += step) {
        const KiteSpline::SplineFrameSample s = table.SampleAtDistance(std::min(d, totalLen));
        const float axisLen = std::clamp(s.Width * 0.2f, 0.4f, 1.5f);
        auto emitAxis = [&](const float dir[3], float r, float g, float b) {
            Kite::SDK::DebugLineDesc l{};
            for (int c = 0; c < 3; ++c) {
                l.From[c] = s.Position[c];
                l.To[c] = s.Position[c] + dir[c] * axisLen;
            }
            l.Color[0] = r; l.Color[1] = g; l.Color[2] = b; l.Color[3] = 1.0f;
            l.DepthTest = 1u;
            out.push_back(l);
        };
        emitAxis(s.Right, 0.95f, 0.25f, 0.25f);
        emitAxis(s.Up, 0.25f, 0.95f, 0.25f);
        emitAxis(s.Tangent, 0.25f, 0.45f, 0.95f);
    }
}

void* SplineCreate(void*, Kite::SDK::EntityRef entity, const char* bytes, std::uint32_t count) {
    try {
        auto value = std::make_unique<Data>();
        if (count && (!bytes || !value->Read(std::string(bytes, count)))) return nullptr;
        value->SceneId = entity.Scene;
        value->EntityId = entity.Entity;
        if (entity.Scene != 0u && entity.Entity != 0u) {
            SceneSplines[{entity.Scene, entity.Entity}] = value.get();
            RebuildSplinePresentation(*value, false);
        }
        return value.release();
    } catch (...) {
        return nullptr;
    }
}

void SplineDestroy(void*, void* value) {
    auto* data = static_cast<Data*>(value);
    std::uint64_t removedScene = 0u;
    std::uint64_t removedEntity = 0u;
    float boundsMin[3]{0.0f, 0.0f, 0.0f};
    float boundsMax[3]{0.0f, 0.0f, 0.0f};
    if (data) {
        removedScene = data->SceneId;
        removedEntity = data->EntityId;
        std::memcpy(boundsMin, data->CachedBoundsMin.data(), sizeof(boundsMin));
        std::memcpy(boundsMax, data->CachedBoundsMax.data(), sizeof(boundsMax));
        DestroySplineRuntimeHandles(*data);
        if (data->SceneId != 0u && data->EntityId != 0u) {
            InvalidateSplineTableCache(data->SceneId, data->EntityId);
            const auto it = SceneSplines.find({data->SceneId, data->EntityId});
            if (it != SceneSplines.end() && it->second == data) {
                SceneSplines.erase(it);
            }
        }
    }
    delete data;
    if (removedScene != 0u && removedEntity != 0u && BusService && BusService->PublishPluginEvent && Owner != 0u) {
        Kite::SDK::Contracts::SplineModifiedEventV1 ev{};
        ev.StructSize = sizeof(ev);
        ev.Version = Kite::SDK::Version;
        ev.SceneId = removedScene;
        ev.EntityId = removedEntity;
        std::memcpy(ev.BoundsMin, boundsMin, sizeof(ev.BoundsMin));
        std::memcpy(ev.BoundsMax, boundsMax, sizeof(ev.BoundsMax));
        BusService->PublishPluginEvent(
            BusService->User, Owner, removedScene,
            Kite::SDK::Contracts::kSplineModifiedEventTopic, &ev, sizeof(ev));
    }
}

bool SplineSerialize(void*, const void* value, Kite::SDK::TextSink sink, void* user) {
    try {
        if (!value || !sink) return false;
        const auto text = static_cast<const Data*>(value)->Write();
        return !text.empty() && sink(user, text.data(), static_cast<std::uint32_t>(text.size()));
    } catch (...) {
        return false;
    }
}

void* SplineClone(void*,
                  const void* value,
                  Kite::SDK::EntityRef destination,
                  const Kite::SDK::EntityRemap*,
                  std::uint32_t) {
    try {
        if (!value) return nullptr;
        auto copy = std::make_unique<Data>(*static_cast<const Data*>(value));
        copy->Running = false;
        copy->SceneId = destination.Scene;
        copy->EntityId = destination.Entity;
        copy->RenderProxyId = 0u;
        copy->DeformerProxyId = 0u;
        copy->ChunkRenderProxyIds.clear();
        copy->DeformerChunkProxyIds.clear();
        copy->PhysicsBodyId = 0u;
        copy->DeformerPhysicsBodyId = 0u;
        copy->HasLastWorldTransformHash = false;
        copy->GeometryDirty = true;
        if (destination.Scene != 0u && destination.Entity != 0u) {
            SceneSplines[{destination.Scene, destination.Entity}] = copy.get();
            RebuildSplinePresentation(*copy, false);
        }
        return copy.release();
    } catch (...) {
        return nullptr;
    }
}

void SplineStart(void*, void* value, Kite::SDK::EntityRef entity) {
    auto* data = static_cast<Data*>(value);
    data->Running = true;
    data->SceneId = entity.Scene;
    data->EntityId = entity.Entity;
    RebuildSplinePresentation(*data, true);
}

void SplineStop(void*, void* value, Kite::SDK::EntityRef) {
    auto* data = static_cast<Data*>(value);
    data->Running = false;
    if (PhysicsService && PhysicsService->DestroyPluginBody && data->SceneId != 0u) {
        if (data->PhysicsBodyId != 0u) {
            PhysicsService->DestroyPluginBody(PhysicsService->User, Owner, data->SceneId, data->PhysicsBodyId);
            data->PhysicsBodyId = 0u;
        }
        if (data->DeformerPhysicsBodyId != 0u) {
            PhysicsService->DestroyPluginBody(PhysicsService->User, Owner, data->SceneId, data->DeformerPhysicsBodyId);
            data->DeformerPhysicsBodyId = 0u;
        }
    }
}

void SplineUpdate(void*, void* value, Kite::SDK::EntityRef entity, Kite::SDK::Phase phase, float) {
    if (!Services || !value || phase != Kite::SDK::Phase::Late) return;
    auto& data = *static_cast<Data*>(value);
    if (!data.Running || !data.Valid()) return;
    if (data.GeometryDirty) {
        RebuildSplinePresentation(data, true);
    } else {
        (void)PollSplineTransformChange(data);
    }
    if (const auto* worldTable = GetOrBuildWorldSplineTable(entity.Scene, entity.Entity)) {
        const auto& entries = worldTable->Entries();
        const float color[]{0.2f, 0.7f, 1.0f, 1.0f};
        for (std::size_t i = 1u; i < entries.size(); ++i) {
            Services->DebugLine(Services->User, Owner, entity.Scene,
                                entries[i - 1u].Position, entries[i].Position, color);
        }
    } else {
        Kite::SDK::Transform transform{};
        if (!Services->GetTransform(Services->User, Owner, entity, &transform)) return;
        for (std::size_t i = 1u; i < data.ControlPoints.size(); ++i) {
            float from[3], to[3];
            TransformPoint(transform, data.ControlPoints[i - 1u].Position.data(), from);
            TransformPoint(transform, data.ControlPoints[i].Position.data(), to);
            const float color[]{0.2f, 0.7f, 1.0f, 1.0f};
            Services->DebugLine(Services->User, Owner, entity.Scene, from, to, color);
        }
    }
}

void SplineUpdateBatch(void*,
                       void* const* instances,
                       const Kite::SDK::EntityRef* entities,
                       std::uint32_t count,
                       Kite::SDK::Phase phase,
                       float) {
    if (!Services || !instances || !entities || count == 0u || phase != Kite::SDK::Phase::Late) return;
    g_ScratchTransforms.resize(count);
    Services->BatchGetTransforms(Services->User, Owner, entities, g_ScratchTransforms.data(), count);
    g_ScratchLines.clear();
    g_ScratchFrameLines.clear();
    std::uint64_t currentScene = 0u;
    auto flushScene = [&]() {
        if (currentScene != 0u) {
            if (!g_ScratchLines.empty()) {
                Services->SubmitDebugLines(Services->User, Owner, currentScene, "Spline",
                                           g_ScratchLines.data(), static_cast<std::uint32_t>(g_ScratchLines.size()));
                g_ScratchLines.clear();
            }
            if (!g_ScratchFrameLines.empty()) {
                Services->SubmitDebugLines(Services->User, Owner, currentScene, "SplineFrames",
                                           g_ScratchFrameLines.data(), static_cast<std::uint32_t>(g_ScratchFrameLines.size()));
                g_ScratchFrameLines.clear();
            }
        }
    };
    for (std::uint32_t idx = 0u; idx < count; ++idx) {
        auto* value = static_cast<Data*>(instances[idx]);
        if (!value || !value->Running || !value->Valid()) continue;
        if (value->GeometryDirty) {
            RebuildSplinePresentation(*value, true);
        } else {
            (void)PollSplineTransformChange(*value);
        }
        const std::uint64_t sceneId = entities[idx].Scene;
        if (sceneId == 0u) continue;
        if (sceneId != currentScene) {
            flushScene();
            currentScene = sceneId;
        }
        if (const auto* worldTable = GetOrBuildWorldSplineTable(sceneId, entities[idx].Entity)) {
            const auto& entries = worldTable->Entries();
            for (std::size_t k = 1u; k < entries.size(); ++k) {
                Kite::SDK::DebugLineDesc desc{};
                std::memcpy(desc.From, entries[k - 1u].Position, sizeof(desc.From));
                std::memcpy(desc.To, entries[k].Position, sizeof(desc.To));
                desc.Color[0] = 0.2f; desc.Color[1] = 0.7f; desc.Color[2] = 1.0f; desc.Color[3] = 1.0f;
                desc.DepthTest = 1u;
                g_ScratchLines.push_back(desc);
            }
            AppendSplineFrameTriads(*worldTable, g_ScratchFrameLines);
        } else {
            const Kite::SDK::Transform& t = g_ScratchTransforms[idx];
            for (std::size_t p = 1u; p < value->ControlPoints.size(); ++p) {
                Kite::SDK::DebugLineDesc desc{};
                TransformPoint(t, value->ControlPoints[p - 1u].Position.data(), desc.From);
                TransformPoint(t, value->ControlPoints[p].Position.data(), desc.To);
                desc.Color[0] = 0.2f; desc.Color[1] = 0.7f; desc.Color[2] = 1.0f; desc.Color[3] = 1.0f;
                desc.DepthTest = 1u;
                g_ScratchLines.push_back(desc);
            }
        }
    }
    flushScene();
}

void* FollowerCreate(void*, Kite::SDK::EntityRef, const char* bytes, std::uint32_t count) {
    try {
        auto value = std::make_unique<FollowerData>();
        if (count && (!bytes || !value->Read(std::string(bytes, count)))) return nullptr;
        return value.release();
    } catch (...) {
        return nullptr;
    }
}

void FollowerDestroy(void*, void* value) { delete static_cast<FollowerData*>(value); }

bool FollowerSerialize(void*, const void* value, Kite::SDK::TextSink sink, void* user) {
    try {
        if (!value || !sink) return false;
        const std::string text = static_cast<const FollowerData*>(value)->Write();
        return !text.empty() && sink(user, text.data(), static_cast<std::uint32_t>(text.size()));
    } catch (...) {
        return false;
    }
}

void* FollowerClone(void*,
                    const void* value,
                    Kite::SDK::EntityRef,
                    const Kite::SDK::EntityRemap* remaps,
                    std::uint32_t remapCount) {
    try {
        if (!value) return nullptr;
        auto copy = std::make_unique<FollowerData>(*static_cast<const FollowerData*>(value));
        copy->Running = false;
        copy->RemapEntities(remaps, remapCount);
        return copy.release();
    } catch (...) {
        return nullptr;
    }
}

void FollowerStart(void*, void* value, Kite::SDK::EntityRef) { static_cast<FollowerData*>(value)->Running = true; }
void FollowerStop(void*, void* value, Kite::SDK::EntityRef) { static_cast<FollowerData*>(value)->Running = false; }

void PublishFollowerStepEvent(const FollowerData& f,
                              const Kite::SDK::EntityRef& entity,
                              const KiteSpline::FollowerStepResult& res) {
    std::uint32_t evKind = 0u;
    if (res.ReachedEnd) evKind = 1u;
    else if (res.Looped) evKind = 2u;
    else if (res.PingPongBounced) evKind = 3u;
    if (evKind == 0u || !BusService || !BusService->PublishPluginEvent || Owner == 0u) return;

    Kite::SDK::Contracts::SplineFollowerEventV1 ev{};
    ev.StructSize = sizeof(ev);
    ev.Version = Kite::SDK::Version;
    ev.SceneId = entity.Scene;
    ev.FollowerEntityId = entity.Entity;
    ev.TargetSplineEntityId = f.TargetSplineEntityUUID;
    ev.EventKind = evKind;
    ev.NormalizedProgress = res.NormalizedProgress;
    ev.Distance = res.Distance;
    BusService->PublishPluginEvent(
        BusService->User, Owner, entity.Scene,
        Kite::SDK::Contracts::kSplineFollowerEventTopic, &ev, sizeof(ev));
}

void FollowerUpdate(void*, void* value, Kite::SDK::EntityRef entity, Kite::SDK::Phase phase, float dt) {
    if (!Services || !value || phase != Kite::SDK::Phase::FixedControls) return;
    auto* f = static_cast<FollowerData*>(value);
    if (!f->Running || !f->Valid() || f->TargetSplineEntityUUID == 0u) return;

    const auto* table = GetOrBuildWorldSplineTable(entity.Scene, f->TargetSplineEntityUUID);
    if (!table) return;

    Kite::SDK::Transform xf{};
    if (!Services->GetTransform(Services->User, Owner, entity, &xf)) return;
    const auto res = f->Step(*table, dt, xf);
    bool movedKinematic = false;
    if (f->UseKinematicPhysics && PhysicsService && PhysicsService->MoveKinematic && dt > 1e-6f) {
        movedKinematic = (PhysicsService->MoveKinematic(
            PhysicsService->User, Owner, entity, xf.Position, xf.Rotation, dt) == Kite::SDK::PhysicsStatus::Ok);
    }
    if (!movedKinematic) {
        Services->SetTransform(Services->User, Owner, entity, &xf);
    }
    PublishFollowerStepEvent(*f, entity, res);
}

void FollowerUpdateBatch(void*,
                         void* const* instances,
                         const Kite::SDK::EntityRef* entities,
                         std::uint32_t count,
                         Kite::SDK::Phase phase,
                         float dt) {
    if (!Services || !instances || !entities || count == 0u || phase != Kite::SDK::Phase::FixedControls) return;
    g_FollowerTransforms.resize(count);
    Services->BatchGetTransforms(Services->User, Owner, entities, g_FollowerTransforms.data(), count);

    std::uint64_t cachedScene = 0u;
    std::uint64_t cachedSplineId = 0u;
    const KiteSpline::SplineArcLengthTable* cachedTable = nullptr;
    bool allKinematic = true;

    for (std::uint32_t i = 0u; i < count; ++i) {
        auto* f = static_cast<FollowerData*>(instances[i]);
        if (!f || !f->Running || !f->Valid() || f->TargetSplineEntityUUID == 0u) continue;
        if (entities[i].Scene != cachedScene || f->TargetSplineEntityUUID != cachedSplineId) {
            cachedScene = entities[i].Scene;
            cachedSplineId = f->TargetSplineEntityUUID;
            cachedTable = GetOrBuildWorldSplineTable(cachedScene, cachedSplineId);
        }
        if (!cachedTable) continue;
        const auto res = f->Step(*cachedTable, dt, g_FollowerTransforms[i]);
        PublishFollowerStepEvent(*f, entities[i], res);
        bool movedKin = false;
        if (f->UseKinematicPhysics && PhysicsService && PhysicsService->MoveKinematic && dt > 1e-6f) {
            movedKin = (PhysicsService->MoveKinematic(
                PhysicsService->User, Owner, entities[i],
                g_FollowerTransforms[i].Position, g_FollowerTransforms[i].Rotation, dt) == Kite::SDK::PhysicsStatus::Ok);
        }
        if (!movedKin) allKinematic = false;
    }
    if (!allKinematic) {
        Services->BatchSetTransforms(Services->User, Owner, entities, g_FollowerTransforms.data(), count);
    }
}

} // namespace

void TransformPoint(const Kite::SDK::Transform& t, const float* point, float* out) {
    const float v[]{point[0] * t.Scale[0], point[1] * t.Scale[1], point[2] * t.Scale[2]};
    const auto* q = t.Rotation;
    const float cross[]{2.0f * (q[2] * v[2] - q[3] * v[1]),
                        2.0f * (q[3] * v[0] - q[1] * v[2]),
                        2.0f * (q[1] * v[1] - q[2] * v[0])};
    out[0] = t.Position[0] + v[0] + q[0] * cross[0] + q[2] * cross[2] - q[3] * cross[1];
    out[1] = t.Position[1] + v[1] + q[0] * cross[1] + q[3] * cross[0] - q[1] * cross[2];
    out[2] = t.Position[2] + v[2] + q[0] * cross[2] + q[1] * cross[1] - q[2] * cross[0];
}

std::uint32_t ComputeSplineSurfaceTagId(std::string_view tagName) noexcept {
    if (tagName.empty()) return 0u;
    std::string lower;
    lower.reserve(tagName.size());
    for (unsigned char c : tagName) {
        lower.push_back(static_cast<char>((c >= 'A' && c <= 'Z') ? (c - 'A' + 'a') : c));
    }
    if (lower == "default") return 0u;
    std::uint32_t h = 2166136261u;
    for (unsigned char c : lower) {
        h ^= c;
        h *= 16777619u;
    }
    return (h == 0u) ? 1u : h;
}

std::uint64_t HashTransform(const Kite::SDK::Transform& t) noexcept {
    std::uint64_t h = 14695981039346656037ull;
    for (int i = 0; i < 3; ++i) HashFloatBytes(h, t.Position[i]);
    for (int i = 0; i < 4; ++i) HashFloatBytes(h, t.Rotation[i]);
    for (int i = 0; i < 3; ++i) HashFloatBytes(h, t.Scale[i]);
    return h;
}

const KiteSpline::SplineArcLengthTable* GetOrBuildLocalSplineTable(const Data& spline) {
    if (!spline.Valid()) return nullptr;
    auto& entry = g_SplineTableCache[{spline.SceneId, spline.EntityId}];
    if (entry.HasLocalTable && !spline.GeometryDirty && entry.GeometryRevision == spline.GeometryRevision) {
        return &entry.LocalTable;
    }
    entry.LocalTable.BuildLocal(spline, 16u);
    entry.GeometryRevision = spline.GeometryRevision;
    entry.GeometryDirty = spline.GeometryDirty;
    entry.HasLocalTable = !entry.LocalTable.Entries().empty();
    return entry.HasLocalTable ? &entry.LocalTable : nullptr;
}

const KiteSpline::SplineArcLengthTable* GetOrBuildWorldSplineTable(std::uint64_t sceneId, std::uint64_t entityId) {
    const auto it = SceneSplines.find({sceneId, entityId});
    if (it == SceneSplines.end() || !it->second || !it->second->Valid()) return nullptr;
    Data& spline = *it->second;

    const Kite::SDK::Transform xf = GetEntityWorldTransform(sceneId, entityId);
    const std::uint64_t xfHash = HashTransform(xf);
    auto& entry = g_SplineTableCache[{sceneId, entityId}];

    if (entry.HasWorldTable &&
        !spline.GeometryDirty &&
        entry.GeometryRevision == spline.GeometryRevision &&
        entry.WorldTransformHash == xfHash) {
        ++CacheStats.WorldTableHits;
        return &entry.WorldTable;
    }

    const bool transformChanged = spline.HasLastWorldTransformHash && spline.LastWorldTransformHash != xfHash;
    spline.LastWorldTransformHash = xfHash;
    spline.HasLastWorldTransformHash = true;

    entry.WorldTable.Build(spline, xf, 16u);
    entry.GeometryRevision = spline.GeometryRevision;
    entry.GeometryDirty = spline.GeometryDirty;
    entry.WorldTransformHash = xfHash;
    entry.HasWorldTable = !entry.WorldTable.Entries().empty();
    ++CacheStats.WorldTableBuilds;

    if (transformChanged && !g_InsideTransformNotify) {
        g_InsideTransformNotify = true;
        PublishSplineBoundsAndRelinkDependents(spline);
        g_InsideTransformNotify = false;
    }

    return entry.HasWorldTable ? &entry.WorldTable : nullptr;
}

void InvalidateSplineTableCache(std::uint64_t sceneId, std::uint64_t entityId) {
    g_SplineTableCache.erase({sceneId, entityId});
}

void ClearAllSplineCaches() {
    g_SplineTableCache.clear();
    g_SourceMeshCache.clear();
    g_ScratchTransforms.clear();
    g_FollowerTransforms.clear();
    g_ScratchLines.clear();
    g_ScratchFrameLines.clear();
    CacheStats = {};
}

void DestroySplineRuntimeHandles(Data& spline) {
    if (ProcGeoService && ProcGeoService->DestroyMeshProxy && spline.SceneId != 0u) {
        SyncProxySlotCount(spline.SceneId, spline.ChunkRenderProxyIds, 0u);
        SyncProxySlotCount(spline.SceneId, spline.DeformerChunkProxyIds, 0u);
    }
    spline.ChunkRenderProxyIds.clear();
    spline.DeformerChunkProxyIds.clear();
    spline.RenderProxyId = 0u;
    spline.DeformerProxyId = 0u;
    if (PhysicsService && PhysicsService->DestroyPluginBody && spline.SceneId != 0u) {
        if (spline.PhysicsBodyId != 0u) {
            PhysicsService->DestroyPluginBody(PhysicsService->User, Owner, spline.SceneId, spline.PhysicsBodyId);
            spline.PhysicsBodyId = 0u;
        }
        if (spline.DeformerPhysicsBodyId != 0u) {
            PhysicsService->DestroyPluginBody(PhysicsService->User, Owner, spline.SceneId, spline.DeformerPhysicsBodyId);
            spline.DeformerPhysicsBodyId = 0u;
        }
    }
}

void CreateOrReplaceStaticMeshCollider(std::uint64_t sceneId,
                                       std::uint64_t entityId,
                                       const std::vector<float>& localVerticesXYZ,
                                       const std::vector<std::uint32_t>& indices,
                                       const std::vector<std::uint32_t>* surfaceTagIds,
                                       std::uint64_t& inOutBodyId,
                                       bool isTrigger) {
    if (!PhysicsService) return;
    if (inOutBodyId != 0u && PhysicsService->DestroyPluginBody) {
        PhysicsService->DestroyPluginBody(PhysicsService->User, Owner, sceneId, inOutBodyId);
        inOutBodyId = 0u;
    }
    if (!PhysicsService->CreateStaticMeshBody || localVerticesXYZ.empty() || indices.empty()) return;

    const Kite::SDK::Transform xf = GetEntityWorldTransform(sceneId, entityId);
    std::vector<float> scaledVerts = localVerticesXYZ;
    for (std::size_t i = 0u; i + 2u < scaledVerts.size(); i += 3u) {
        scaledVerts[i + 0u] *= xf.Scale[0];
        scaledVerts[i + 1u] *= xf.Scale[1];
        scaledVerts[i + 2u] *= xf.Scale[2];
    }

    Kite::SDK::StaticMeshBodyDescPOD bodyDesc{};
    bodyDesc.StructSize = sizeof(bodyDesc);
    bodyDesc.Version = Kite::SDK::Version;
    std::memcpy(bodyDesc.Position, xf.Position, sizeof(bodyDesc.Position));
    std::memcpy(bodyDesc.RotationWxyz, xf.Rotation, sizeof(bodyDesc.RotationWxyz));
    bodyDesc.VerticesXYZ = scaledVerts.data();
    bodyDesc.VertexCount = static_cast<std::uint32_t>(scaledVerts.size() / 3u);
    bodyDesc.Indices = indices.data();
    bodyDesc.IndexCount = static_cast<std::uint32_t>(indices.size());
    if (surfaceTagIds && !surfaceTagIds->empty()) {
        bodyDesc.PerTriangleSurfaceTagIds = surfaceTagIds->data();
        bodyDesc.TriangleTagCount = static_cast<std::uint32_t>(surfaceTagIds->size());
    }
    bodyDesc.ActiveEdgeCosThreshold = 0.9659258f;
    bodyDesc.Friction = 0.6f;
    bodyDesc.IsTrigger = isTrigger ? 1u : 0u;
    bodyDesc.UserData = entityId;
    (void)PhysicsService->CreateStaticMeshBody(PhysicsService->User, Owner, sceneId, &bodyDesc, &inOutBodyId);
}

void RebuildSplinePresentation(Data& spline, bool buildPhysicsIfReady) {
    if (!spline.Valid() || spline.SceneId == 0u || spline.EntityId == 0u) return;

    KiteSpline::SplineArcLengthTable localTable;
    localTable.BuildLocal(spline, 16u);
    localTable.ComputeBounds(spline.CachedBoundsMin.data(), spline.CachedBoundsMax.data());

    if (ProcGeoService) {
        if (spline.EnableExtrusion) {
            const KiteSpline::ExtrudedSplineResult extruded = KiteSpline::SplineExtruder::Build(spline, 3u);
            if (!extruded.Chunks.empty()) {
                SyncProxySlotCount(spline.SceneId, spline.ChunkRenderProxyIds, extruded.Chunks.size());
                for (std::size_t ci = 0u; ci < extruded.Chunks.size(); ++ci) {
                    const auto& chunk = extruded.Chunks[ci];
                    std::array<Kite::SDK::ProceduralMeshLODDescPOD, 4> lodDescs{};
                    const std::uint32_t lodCount = static_cast<std::uint32_t>(
                        std::min<std::size_t>(chunk.LODs.size(), lodDescs.size()));
                    for (std::uint32_t i = 0u; i < lodCount; ++i) {
                        lodDescs[i].StructSize = sizeof(Kite::SDK::ProceduralMeshLODDescPOD);
                        lodDescs[i].Version = Kite::SDK::Version;
                        lodDescs[i].Vertices = chunk.LODs[i].Vertices.data();
                        lodDescs[i].VertexCount = static_cast<std::uint32_t>(chunk.LODs[i].Vertices.size());
                        lodDescs[i].Indices = chunk.LODs[i].Indices.data();
                        lodDescs[i].IndexCount = static_cast<std::uint32_t>(chunk.LODs[i].Indices.size());
                        lodDescs[i].MaxDistance = chunk.LODs[i].MaxDistance;
                    }
                    const char* matPath = (chunk.MaterialSlot < spline.MaterialSlots.size() &&
                                           !spline.MaterialSlots[chunk.MaterialSlot].empty())
                        ? spline.MaterialSlots[chunk.MaterialSlot].c_str()
                        : (spline.MaterialPath.empty() ? nullptr : spline.MaterialPath.c_str());
                    UploadProxyChain(spline.SceneId, spline.EntityId, spline.ChunkRenderProxyIds[ci],
                                     lodDescs.data(), lodCount, chunk.LocalBoundsMin, chunk.LocalBoundsMax, matPath);
                }
                spline.RenderProxyId = spline.ChunkRenderProxyIds[0];

                if (buildPhysicsIfReady && spline.GenerateCollider &&
                    !extruded.PhysicsVerticesXYZ.empty() && !extruded.PhysicsIndices.empty()) {
                    CreateOrReplaceStaticMeshCollider(
                        spline.SceneId, spline.EntityId,
                        extruded.PhysicsVerticesXYZ, extruded.PhysicsIndices, &extruded.PhysicsSurfaceTagIds,
                        spline.PhysicsBodyId);
                }
            }
        } else {
            SyncProxySlotCount(spline.SceneId, spline.ChunkRenderProxyIds, 0u);
            spline.RenderProxyId = 0u;
        }
    }

    RebuildSplineDeformer(spline, localTable, buildPhysicsIfReady);

    if (!spline.GenerateCollider && PhysicsService && PhysicsService->DestroyPluginBody) {
        if (spline.PhysicsBodyId != 0u) {
            PhysicsService->DestroyPluginBody(PhysicsService->User, Owner, spline.SceneId, spline.PhysicsBodyId);
            spline.PhysicsBodyId = 0u;
        }
        if (spline.DeformerPhysicsBodyId != 0u) {
            PhysicsService->DestroyPluginBody(PhysicsService->User, Owner, spline.SceneId, spline.DeformerPhysicsBodyId);
            spline.DeformerPhysicsBodyId = 0u;
        }
    }

    spline.GeometryDirty = false;
    ++spline.GeometryRevision;
    InvalidateSplineTableCache(spline.SceneId, spline.EntityId);
    spline.LastWorldTransformHash = HashTransform(GetEntityWorldTransform(spline.SceneId, spline.EntityId));
    spline.HasLastWorldTransformHash = true;
}

void NotifySplineModifiedImpl(Data& spline) {
    if (!spline.Valid()) return;
    RebuildSplinePresentation(spline, spline.Running);
    if (!g_InsideTransformNotify) {
        g_InsideTransformNotify = true;
        PublishSplineBoundsAndRelinkDependents(spline);
        g_InsideTransformNotify = false;
    }
}

bool PollSplineTransformChange(Data& spline) {
    if (!spline.Valid() || spline.SceneId == 0u || spline.EntityId == 0u || !Services || !Services->GetTransform) {
        return false;
    }
    const std::uint64_t currentHash = HashTransform(GetEntityWorldTransform(spline.SceneId, spline.EntityId));
    if (spline.HasLastWorldTransformHash && spline.LastWorldTransformHash == currentHash) {
        return false;
    }
    spline.LastWorldTransformHash = currentHash;
    spline.HasLastWorldTransformHash = true;
    InvalidateSplineTableCache(spline.SceneId, spline.EntityId);
    if (!g_InsideTransformNotify) {
        g_InsideTransformNotify = true;
        PublishSplineBoundsAndRelinkDependents(spline);
        g_InsideTransformNotify = false;
    }
    return true;
}

void RegisterSplineComponentHooks(Kite::SDK::ComponentType& outSpline,
                                  Kite::SDK::ComponentType& outFollower) {
    outSpline = {};
    outSpline.StructSize = sizeof(outSpline);
    outSpline.TypeId = "kite.spline/Spline";
    outSpline.Schema = 2;
    outSpline.Required = true;
    outSpline.Create = SplineCreate;
    outSpline.Destroy = SplineDestroy;
    outSpline.Serialize = SplineSerialize;
    outSpline.Clone = SplineClone;
    outSpline.Start = SplineStart;
    outSpline.Stop = SplineStop;
    outSpline.Update = SplineUpdate;
    outSpline.UpdateBatch = SplineUpdateBatch;

    outFollower = {};
    outFollower.StructSize = sizeof(outFollower);
    outFollower.TypeId = "kite.spline/SplineFollower";
    outFollower.Schema = 1;
    outFollower.Required = true;
    outFollower.ContainsEntityReferences = true;
    outFollower.Create = FollowerCreate;
    outFollower.Destroy = FollowerDestroy;
    outFollower.Serialize = FollowerSerialize;
    outFollower.Clone = FollowerClone;
    outFollower.Start = FollowerStart;
    outFollower.Stop = FollowerStop;
    outFollower.Update = FollowerUpdate;
    outFollower.UpdateBatch = FollowerUpdateBatch;
}

} // namespace KiteSpline::Runtime
