#include <Kite/PluginSDK.hpp>
#include <Kite/Contracts/WorldPluginContracts.hpp>
#include <KiteTerrain/NativeTerrain.hpp>
#include <KiteTerrain/TerrainContainer.hpp>
#include <KiteTerrain/TerrainErosion.hpp>
#include <KiteTerrain/TerrainHeightmapIO.hpp>
#include <KiteTerrain/TerrainMeshBuilder.hpp>
#include <KiteTerrain/TerrainPhysics.hpp>
#include <KiteTerrain/TerrainQuery.hpp>
#include <KiteTerrain/TerrainSplineCarver.hpp>
#include <KiteTerrain/TerrainStreamPager.hpp>
#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>
#include <memory>
#include <mutex>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>
namespace {
using Data=KiteTerrain::NativeTerrain;
const Kite::SDK::RuntimeServices* services=nullptr;
const Kite::SDK::ProceduralGeometryService* procGeoService=nullptr;
const Kite::SDK::PhysicsService* physicsService=nullptr;
const Kite::SDK::NavigationService* navService=nullptr;
const Kite::SDK::AssetIOService* assetIOService=nullptr;
const Kite::SDK::WorldQueryService* worldQueryService=nullptr;
const Kite::SDK::PluginBusService* busService=nullptr;
const Kite::SDK::SimulationScaleService* simScaleService=nullptr;
std::uint64_t owner=0;
std::uint64_t splineModifiedSubId=0u;
constexpr std::uint64_t kTerrainWalkableProviderId = 1u;
constexpr std::uint64_t kTerrainWorldQueryProviderId = 1u;
struct TrackedTerrain {
    Kite::SDK::EntityRef Entity{};
    Data* Instance=nullptr;
};
std::mutex instancesMutex;
std::vector<TrackedTerrain> trackedInstances;
std::unordered_map<Data*, std::unique_ptr<KiteTerrain::TerrainStreamPager>> g_StreamPagers;

KiteTerrain::TerrainStreamPager* GetOrCreateStreamPager(Data& data) {
    auto it = g_StreamPagers.find(&data);
    if (it != g_StreamPagers.end()) {
        return it->second.get();
    }
    auto pager = std::make_unique<KiteTerrain::TerrainStreamPager>();
    KiteTerrain::TerrainStreamingConfig cfg{};
    cfg.Enabled = data.EnableStreaming;
    cfg.StreamInRadius = data.StreamInRadius;
    cfg.StreamOutRadius = data.StreamOutRadius;
    cfg.RamBudgetBytes = data.StreamRamBudgetBytes;
    cfg.VramBudgetBytes = data.StreamVramBudgetBytes;
    cfg.MaxConcurrentLoads = data.StreamMaxConcurrentLoads;
    if (!data.DataPath.empty() && assetIOService && owner != 0u) {
        if (!pager->InitializeFromVfs(data.DataPath.c_str(), assetIOService, owner, data, cfg)) {
            pager->InitializeInMemory(data, cfg);
        }
    } else {
        pager->InitializeInMemory(data, cfg);
    }
    auto* raw = pager.get();
    g_StreamPagers.emplace(&data, std::move(pager));
    return raw;
}
std::vector<Kite::SDK::Transform> scratchTransforms;
std::vector<Kite::SDK::DebugLineDesc> scratchLines;
std::vector<Kite::SDK::DebugLineDesc> scratchChunkBoundLines;
std::vector<Kite::SDK::DebugLineDesc> scratchLodColorLines;
std::vector<Kite::SDK::DebugLineDesc> scratchSlopeLines;
std::vector<Kite::SDK::DebugLineDesc> scratchStreamingRingLines;

KiteTerrain::TerrainStreamPager::ChunkEventFn MakeStreamingMountCallback(Data& data) {
    return [&data](std::uint32_t chunkIdx, const KiteTerrain::StreamedChunkSlot& slot) {
        if (data.Running) {
            KiteTerrain::TerrainPhysics::SyncSingleChunkPhysicsBodyFromPayload(
                services, physicsService, owner, data,
                chunkIdx, slot.ChunkX, slot.ChunkZ, slot.Payload.ChunkSide,
                slot.Payload.LocalHeights, slot.Payload.LocalHoles);
        }
        if (navService && navService->InvalidateWalkableBounds && data.SceneId != 0u) {
            navService->InvalidateWalkableBounds(
                navService->User, owner, data.SceneId, slot.WorldBoundsMin.data(), slot.WorldBoundsMax.data());
        }
    };
}

KiteTerrain::TerrainStreamPager::ChunkEventFn MakeStreamingEvictCallback(Data& data) {
    return [&data](std::uint32_t chunkIdx, const KiteTerrain::StreamedChunkSlot& slot) {
        KiteTerrain::TerrainPhysics::DestroySingleChunkPhysicsBody(physicsService, owner, data, chunkIdx);
        if (navService && navService->InvalidateWalkableBounds && data.SceneId != 0u) {
            navService->InvalidateWalkableBounds(
                navService->User, owner, data.SceneId, slot.WorldBoundsMin.data(), slot.WorldBoundsMax.data());
        }
    };
}

void AppendDebugCircleXZ(std::vector<Kite::SDK::DebugLineDesc>& dst,
                         float cx,
                         float y,
                         float cz,
                         float radius,
                         float r,
                         float g,
                         float b) {
    constexpr int kSegs = 32;
    constexpr float kTwoPi = 6.28318530718f;
    for (int i = 0; i < kSegs; ++i) {
        const float a0 = (static_cast<float>(i) / static_cast<float>(kSegs)) * kTwoPi;
        const float a1 = (static_cast<float>(i + 1) / static_cast<float>(kSegs)) * kTwoPi;
        Kite::SDK::DebugLineDesc d{};
        d.From[0] = cx + std::cos(a0) * radius;
        d.From[1] = y;
        d.From[2] = cz + std::sin(a0) * radius;
        d.To[0] = cx + std::cos(a1) * radius;
        d.To[1] = y;
        d.To[2] = cz + std::sin(a1) * radius;
        d.Color[0] = r; d.Color[1] = g; d.Color[2] = b; d.Color[3] = 1.0f;
        d.DepthTest = 1u;
        dst.push_back(d);
    }
}

void TrackInstance(Kite::SDK::EntityRef entity, Data* instance) {
    if(!instance) return;
    std::lock_guard<std::mutex> lock(instancesMutex);
    for(auto& entry : trackedInstances) {
        if(entry.Instance==instance) { entry.Entity=entity; return; }
    }
    trackedInstances.push_back(TrackedTerrain{entity, instance});
}
void UntrackInstance(Data* instance) {
    std::lock_guard<std::mutex> lock(instancesMutex);
    trackedInstances.erase(
        std::remove_if(trackedInstances.begin(), trackedInstances.end(),
                       [instance](const TrackedTerrain& e) { return e.Instance==instance; }),
        trackedInstances.end());
}
std::uint32_t ComputeSurfaceTagId(std::string_view tagName) noexcept {
    return KiteTerrain::ComputeSurfaceTagId(tagName);
}

bool SampleSceneTerrainSurface(std::uint64_t sceneId,
                               float worldX,
                               float worldZ,
                               Kite::SDK::Contracts::TerrainSurfaceSampleV1& outSample) {
    outSample = {};
    outSample.StructSize = sizeof(outSample);
    outSample.Version = Kite::SDK::Version;
    if (!services || !services->GetTransform || sceneId == 0u) {
        return false;
    }

    struct Candidate {
        Kite::SDK::EntityRef Entity{};
        Data* Instance = nullptr;
    };
    std::vector<Candidate> candidates;
    {
        std::lock_guard<std::mutex> lock(instancesMutex);
        for (const auto& entry : trackedInstances) {
            if (entry.Entity.Scene == sceneId && entry.Instance && entry.Instance->Valid()) {
                candidates.push_back(Candidate{entry.Entity, entry.Instance});
            }
        }
    }

    for (const auto& c : candidates) {
        Kite::SDK::Transform xf{};
        xf.Rotation[0] = 1.0f;
        xf.Scale[0] = xf.Scale[1] = xf.Scale[2] = 1.0f;
        if (!services->GetTransform(services->User, owner, c.Entity, &xf)) {
            continue;
        }
        Kite::SDK::Contracts::TerrainSurfaceSampleV1 sample{};
        if (KiteTerrain::SampleTerrainSurfaceAtWorldXZ(*c.Instance, xf, worldX, worldZ, sample)) {
            outSample = sample;
            return true;
        }
    }
    return false;
}

bool WorldQuerySampleTerrain(void*,
                             std::uint64_t sceneId,
                             float worldX,
                             float worldZ,
                             Kite::SDK::WorldTerrainSamplePOD* outSample) {
    if (!outSample) return false;
    *outSample = {};
    outSample->StructSize = sizeof(*outSample);
    outSample->Version = Kite::SDK::Version;

    Kite::SDK::Contracts::TerrainSurfaceSampleV1 s{};
    if (!SampleSceneTerrainSurface(sceneId, worldX, worldZ, s)) {
        return false;
    }
    outSample->Valid = s.Found;
    outSample->IsHole = s.IsHole;
    outSample->Height = s.Height;
    outSample->Normal[0] = s.Normal[0];
    outSample->Normal[1] = s.Normal[1];
    outSample->Normal[2] = s.Normal[2];
    outSample->SurfaceTagId = s.DominantSurfaceTagId;
    outSample->DominantLayerIndex = s.LayerIndices[0];
    return true;
}

bool PluginBusSampleSurface(void*,
                            std::uint64_t sceneId,
                            float worldX,
                            float worldZ,
                            Kite::SDK::Contracts::TerrainSurfaceSampleV1* outSample) {
    if (!outSample) return false;
    return SampleSceneTerrainSurface(sceneId, worldX, worldZ, *outSample);
}

const Kite::SDK::Contracts::TerrainSurfaceInterfaceV1 g_TerrainSurfaceInterface{
    sizeof(Kite::SDK::Contracts::TerrainSurfaceInterfaceV1),
    Kite::SDK::Version,
    nullptr,
    &PluginBusSampleSurface
};

bool PluginBusSampleFlowmap(void*,
                            std::uint64_t sceneId,
                            float worldX,
                            float worldZ,
                            Kite::SDK::Contracts::TerrainFlowmapSampleV1* outSample) {
    if (!outSample) return false;
    *outSample = {};
    outSample->StructSize = sizeof(*outSample);
    outSample->Version = Kite::SDK::Version;
    if (!services || !services->GetTransform || sceneId == 0u) return false;

    std::lock_guard<std::mutex> lock(instancesMutex);
    for (const auto& entry : trackedInstances) {
        if (entry.Entity.Scene != sceneId || !entry.Instance || !entry.Instance->Valid()) continue;
        const Data& tData = *entry.Instance;
        Kite::SDK::Transform xf{{0.f,0.f,0.f},{1.f,0.f,0.f,0.f},{1.f,1.f,1.f}};
        (void)services->GetTransform(services->User, owner, entry.Entity, &xf);
        const float lx = worldX - xf.Position[0];
        const float lz = worldZ - xf.Position[2];
        const float maxW = float(tData.Width > 1u ? tData.Width - 1u : 0u) * tData.Spacing;
        const float maxD = float(tData.Depth > 1u ? tData.Depth - 1u : 0u) * tData.Spacing;
        if (lx < 0.0f || lz < 0.0f || lx > maxW || lz > maxD) continue;
        const std::uint32_t gx = std::min<std::uint32_t>(tData.Width - 1u, static_cast<std::uint32_t>(std::lround(lx / std::max(0.01f, tData.Spacing))));
        const std::uint32_t gz = std::min<std::uint32_t>(tData.Depth - 1u, static_cast<std::uint32_t>(std::lround(lz / std::max(0.01f, tData.Spacing))));
        const std::size_t idx = std::size_t(gz) * tData.Width + gx;
        outSample->Found = 1u;
        if (idx < tData.ErosionFlowMask.size()) {
            outSample->FlowWeight = static_cast<float>(tData.ErosionFlowMask[idx]) / 255.0f;
        }
        if (idx < tData.ErosionDepositionMask.size()) {
            outSample->DepositionWeight = static_cast<float>(tData.ErosionDepositionMask[idx]) / 255.0f;
        }
        return true;
    }
    return false;
}

const Kite::SDK::Contracts::TerrainFlowmapInterfaceV1 g_TerrainFlowmapInterface{
    sizeof(Kite::SDK::Contracts::TerrainFlowmapInterfaceV1),
    Kite::SDK::Version,
    nullptr,
    &PluginBusSampleFlowmap
};
void* Create(void*,Kite::SDK::EntityRef entity,const char* bytes,std::uint32_t count) {
    try {
        auto value=std::make_unique<Data>();
        if(count && (!bytes||!value->Read(std::string(bytes,count)))) return nullptr;
        value->SceneId = entity.Scene;
        value->EntityId = entity.Entity;
        if(value->EnableStreaming) {
            value->EnsureRuntimeStorage(false);
            Data* raw=value.release();
            TrackInstance(entity, raw);
            (void)GetOrCreateStreamPager(*raw);
            return raw;
        }
        if(!value->DataPath.empty() && assetIOService) {
            (void)KiteTerrain::TerrainContainer::LoadFromVfs(value->DataPath.c_str(), assetIOService, owner, *value);
        }
        value->EnsureRuntimeStorage(false);
        Data* raw=value.release();
        TrackInstance(entity, raw);
        KiteTerrain::TerrainMeshBuilder::SyncChunkMeshesAndMaterials(services, procGeoService, owner, *raw, true);
        return raw;
    }
    catch(...) { return nullptr; }
}
void Destroy(void*,void* value) {
    Data* data=static_cast<Data*>(value);
    if(data) {
        if(auto it = g_StreamPagers.find(data); it != g_StreamPagers.end()) {
            it->second->Shutdown(procGeoService, simScaleService, owner, *data, MakeStreamingEvictCallback(*data));
            g_StreamPagers.erase(it);
        }
        KiteTerrain::TerrainPhysics::DestroyPhysicsHandles(physicsService, owner, *data);
        KiteTerrain::TerrainMeshBuilder::DestroyRenderHandles(procGeoService, owner, *data);
    }
    UntrackInstance(data);
    delete data;
}
bool Serialize(void*,const void* value,Kite::SDK::TextSink sink,void* user) {
    try { if(!value||!sink) return false; auto text=static_cast<const Data*>(value)->Write(); return !text.empty()&&sink(user,text.data(),static_cast<std::uint32_t>(text.size())); }
    catch(...) { return false; }
}
void* Clone(void*,const void* value,Kite::SDK::EntityRef entity,const Kite::SDK::EntityRemap*,std::uint32_t) {
    try {
        if(!value) return nullptr;
        auto copy=std::make_unique<Data>(*static_cast<const Data*>(value));
        if(copy->Heights.empty()) {
            copy->EnsureRuntimeStorage(false);
        }
        copy->SceneId = entity.Scene;
        copy->EntityId = entity.Entity;
        copy->Running=false;
        copy->AlbedoArrayTexId = 0u;
        copy->NormalArrayTexId = 0u;
        copy->ORMArrayTexId = 0u;
        copy->Splat0ArrayTexId = 0u;
        copy->Splat1ArrayTexId = 0u;
        for(auto& c : copy->Chunks) { c.RenderProxyId = 0u; c.PhysicsBodyId = 0u; c.PhysicsIsMesh = false; c.PhysicsHasHoles = false; c.DirtyFlags = 0x3Fu; }
        Data* raw=copy.release();
        TrackInstance(entity, raw);
        KiteTerrain::TerrainMeshBuilder::SyncChunkMeshesAndMaterials(services, procGeoService, owner, *raw, true);
        return raw;
    }
    catch(...) { return nullptr; }
}
void Start(void*,void* value,Kite::SDK::EntityRef entity) {
    auto* data=static_cast<Data*>(value);
    data->Running=true;
    data->SceneId=entity.Scene;
    data->EntityId=entity.Entity;
    if(data->EnableStreaming) {
        auto* pager = GetOrCreateStreamPager(*data);
        pager->SyncHlodVisibility(procGeoService, owner, *data);
        if(simScaleService && simScaleService->GetPrimaryObserverPosition &&
           simScaleService->StructSize >= sizeof(Kite::SDK::SimulationScaleService)) {
            float obs3[3]{};
            std::uint8_t hasObs = 0u;
            if(simScaleService->GetPrimaryObserverPosition(
                   simScaleService->User, owner, data->SceneId, obs3, &hasObs) == Kite::SDK::SimulationScaleStatus::Ok &&
               hasObs != 0u) {
                Kite::SDK::Transform xf{{0,0,0},{1,0,0,0},{1,1,1}};
                if(services && services->GetTransform) {
                    (void)services->GetTransform(services->User, owner, entity, &xf);
                }
                pager->Tick(services, procGeoService, simScaleService, assetIOService, owner, *data, xf, obs3,
                            MakeStreamingMountCallback(*data), MakeStreamingEvictCallback(*data));
            }
        }
        return;
    }
    KiteTerrain::TerrainMeshBuilder::SyncChunkMeshesAndMaterials(services, procGeoService, owner, *data, false);
    KiteTerrain::TerrainPhysics::SyncChunkPhysicsBodies(services, physicsService, owner, *data, true);
}
void Stop(void*,void* value,Kite::SDK::EntityRef) {
    auto* data=static_cast<Data*>(value);
    data->Running=false;
    if(auto it = g_StreamPagers.find(data); it != g_StreamPagers.end()) {
        it->second->Shutdown(procGeoService, simScaleService, owner, *data, MakeStreamingEvictCallback(*data));
    }
    KiteTerrain::TerrainPhysics::DestroyPhysicsHandles(physicsService, owner, *data);
}
void TransformPoint(const Kite::SDK::Transform& t,const float* point,float* out) {
    const float v[]{point[0]*t.Scale[0],point[1]*t.Scale[1],point[2]*t.Scale[2]};
    const auto* q=t.Rotation;
    const float cross[]{2*(q[2]*v[2]-q[3]*v[1]),2*(q[3]*v[0]-q[1]*v[2]),2*(q[1]*v[1]-q[2]*v[0])};
    out[0]=t.Position[0]+v[0]+q[0]*cross[0]+q[2]*cross[2]-q[3]*cross[1];
    out[1]=t.Position[1]+v[1]+q[0]*cross[1]+q[3]*cross[0]-q[1]*cross[2];
    out[2]=t.Position[2]+v[2]+q[0]*cross[2]+q[1]*cross[1]-q[2]*cross[0];
}
void Line(Kite::SDK::EntityRef entity,const Kite::SDK::Transform& t,const float* a,const float* b) {
    float from[3],to[3]; TransformPoint(t,a,from); TransformPoint(t,b,to);
    const float color[]{0.3f,1.f,0.2f,1.f}; services->DebugLine(services->User,owner,entity.Scene,from,to,color);
}
void Update(void*,void* value,Kite::SDK::EntityRef entity,Kite::SDK::Phase phase,float) {
    if(!services||!value||phase!=Kite::SDK::Phase::Late) return;
    auto& data=*static_cast<Data*>(value); if(!data.Running||!data.Valid()) return;
    if(data.EnableStreaming || data.Heights.empty()) return;
    KiteTerrain::TerrainMeshBuilder::SyncChunkMeshesAndMaterials(services, procGeoService, owner, data, false);
    KiteTerrain::TerrainPhysics::SyncChunkPhysicsBodies(services, physicsService, owner, data, false);
    Kite::SDK::Transform transform{}; if(!services->GetTransform(services->User,owner,entity,&transform)) return;
    const auto stride=std::max(1u,std::max(data.Width,data.Depth)/16);
    const auto point=[&](unsigned x,unsigned z,float* p) { p[0]=x*data.Spacing; p[1]=data.Elevation+data.Heights[z*data.Width+x]; p[2]=z*data.Spacing; };
    for(unsigned z=0;z<data.Depth;z+=stride) for(unsigned x=0;x<data.Width;x+=stride) {
        float a[3],b[3]; point(x,z,a);
        if(x+stride<data.Width) { point(x+stride,z,b); Line(entity,transform,a,b); }
        if(z+stride<data.Depth) { point(x,z+stride,b); Line(entity,transform,a,b); }
    }
}
void UpdateBatch(void*,void* const* instances,const Kite::SDK::EntityRef* entities,std::uint32_t count,Kite::SDK::Phase phase,float) {
    if(!services||!instances||!entities||count==0u||phase!=Kite::SDK::Phase::Late) return;
    scratchTransforms.resize(count);
    services->BatchGetTransforms(services->User,owner,entities,scratchTransforms.data(),count);
    scratchLines.clear();
    scratchChunkBoundLines.clear();
    scratchLodColorLines.clear();
    scratchSlopeLines.clear();
    scratchStreamingRingLines.clear();
    std::uint64_t currentScene=0u;
    auto flushScene=[&]() {
        if(currentScene==0u) return;
        if(!scratchLines.empty()) {
            services->SubmitDebugLines(services->User,owner,currentScene,"Terrain",scratchLines.data(),static_cast<std::uint32_t>(scratchLines.size()));
            scratchLines.clear();
        }
        if(!scratchChunkBoundLines.empty()) {
            services->SubmitDebugLines(services->User,owner,currentScene,"TerrainChunkBounds",scratchChunkBoundLines.data(),static_cast<std::uint32_t>(scratchChunkBoundLines.size()));
            scratchChunkBoundLines.clear();
        }
        if(!scratchLodColorLines.empty()) {
            services->SubmitDebugLines(services->User,owner,currentScene,"TerrainLODColors",scratchLodColorLines.data(),static_cast<std::uint32_t>(scratchLodColorLines.size()));
            scratchLodColorLines.clear();
        }
        if(!scratchSlopeLines.empty()) {
            services->SubmitDebugLines(services->User,owner,currentScene,"TerrainSlopeHeatmap",scratchSlopeLines.data(),static_cast<std::uint32_t>(scratchSlopeLines.size()));
            scratchSlopeLines.clear();
        }
        if(!scratchStreamingRingLines.empty()) {
            services->SubmitDebugLines(services->User,owner,currentScene,"StreamingRings",scratchStreamingRingLines.data(),static_cast<std::uint32_t>(scratchStreamingRingLines.size()));
            scratchStreamingRingLines.clear();
        }
    };
    auto pushColored=[&](std::vector<Kite::SDK::DebugLineDesc>& dst, const Kite::SDK::Transform& t,const float* a,const float* b, float r, float g, float bl) {
        Kite::SDK::DebugLineDesc desc{};
        TransformPoint(t,a,desc.From);
        TransformPoint(t,b,desc.To);
        desc.Color[0]=r; desc.Color[1]=g; desc.Color[2]=bl; desc.Color[3]=1.f;
        desc.DepthTest=1u;
        dst.push_back(desc);
    };
    auto pushDesc=[&](const Kite::SDK::Transform& t,const float* a,const float* b) {
        pushColored(scratchLines, t, a, b, 0.3f, 1.f, 0.2f);
    };
    for(std::uint32_t idx=0;idx<count;++idx) {
        auto* data=static_cast<Data*>(instances[idx]);
        if(!data||!data->Running||!data->Valid()) continue;
        const std::uint64_t sceneId=entities[idx].Scene;
        if(sceneId==0u) continue;
        if(sceneId!=currentScene) {
            flushScene();
            currentScene=sceneId;
        }
        const Kite::SDK::Transform& t=scratchTransforms[idx];
        if(data->EnableStreaming) {
            auto* pager = GetOrCreateStreamPager(*data);
            float obs3[3]{
                t.Position[0] + 0.5f * static_cast<float>(data->Width - 1u) * data->Spacing * t.Scale[0],
                data->Elevation,
                t.Position[2] + 0.5f * static_cast<float>(data->Depth - 1u) * data->Spacing * t.Scale[2]
            };
            if(simScaleService && simScaleService->GetPrimaryObserverPosition &&
               simScaleService->StructSize >= sizeof(Kite::SDK::SimulationScaleService)) {
                float queried[3]{};
                std::uint8_t hasObs = 0u;
                if(simScaleService->GetPrimaryObserverPosition(
                       simScaleService->User, owner, sceneId, queried, &hasObs) == Kite::SDK::SimulationScaleStatus::Ok &&
                   hasObs != 0u) {
                    obs3[0] = queried[0]; obs3[1] = queried[1]; obs3[2] = queried[2];
                }
            }
            pager->Tick(services, procGeoService, simScaleService, assetIOService, owner, *data, t, obs3,
                        MakeStreamingMountCallback(*data), MakeStreamingEvictCallback(*data));
            const float ringY = t.Position[1] + data->Elevation + 2.0f;
            AppendDebugCircleXZ(scratchStreamingRingLines, obs3[0], ringY, obs3[2],
                                pager->GetConfig().StreamInRadius, 0.2f, 0.95f, 0.3f);
            AppendDebugCircleXZ(scratchStreamingRingLines, obs3[0], ringY, obs3[2],
                                pager->EffectiveStreamOutRadius(), 1.0f, 0.55f, 0.1f);
            continue;
        }
        KiteTerrain::TerrainMeshBuilder::SyncChunkMeshesAndMaterials(services, procGeoService, owner, *data, false);
        KiteTerrain::TerrainPhysics::SyncChunkPhysicsBodies(services, physicsService, owner, *data, false);
        if(data->Heights.empty()) continue;
        const auto stride=std::max(1u,std::max(data->Width,data->Depth)/16);
        const auto point=[&](unsigned x,unsigned z,float* p) {
            p[0]=x*data->Spacing;
            p[1]=data->Elevation+data->Heights[z*data->Width+x];
            p[2]=z*data->Spacing;
        };
        for(unsigned z=0;z<data->Depth;z+=stride) for(unsigned x=0;x<data->Width;x+=stride) {
            float a[3],b[3]; point(x,z,a);
            if(x+stride<data->Width) { point(x+stride,z,b); pushDesc(t,a,b); }
            if(z+stride<data->Depth) { point(x,z+stride,b); pushDesc(t,a,b); }
            // M24 TerrainSlopeHeatmap channel: color-coded slope normal ticks
            if(x+1u<data->Width && z+1u<data->Depth) {
                const float hx = (data->Heights[z*data->Width+(x+1u)] - data->Heights[z*data->Width+x]) / std::max(1e-4f, data->Spacing);
                const float hz = (data->Heights[(z+1u)*data->Width+x] - data->Heights[z*data->Width+x]) / std::max(1e-4f, data->Spacing);
                const float slopeNorm = std::min(1.0f, std::hypot(hx, hz) / 1.0f);
                const float top[3]{a[0], a[1] + 1.5f, a[2]};
                pushColored(scratchSlopeLines, t, a, top, slopeNorm, 1.0f - slopeNorm * 0.8f, 0.1f);
            }
        }
        // M24 TerrainChunkBounds & TerrainLODColors channels
        const std::uint32_t cxCount = data->ChunksX();
        const std::uint32_t czCount = data->ChunksZ();
        const std::uint32_t cStep = (data->ChunkSize > 1u) ? (data->ChunkSize - 1u) : 1u;
        for(std::uint32_t cz = 0u; cz < czCount; ++cz) {
            for(std::uint32_t cx = 0u; cx < cxCount; ++cx) {
                const float minX = static_cast<float>(cx * cStep) * data->Spacing;
                const float minZ = static_cast<float>(cz * cStep) * data->Spacing;
                const float maxX = static_cast<float>(std::min((cx + 1u) * cStep, data->Width - 1u)) * data->Spacing;
                const float maxZ = static_cast<float>(std::min((cz + 1u) * cStep, data->Depth - 1u)) * data->Spacing;
                const float yLo = data->Elevation + data->MinHeight;
                const float yHi = data->Elevation + data->MaxHeight;
                const float c0[3]{minX, yLo, minZ}, c1[3]{maxX, yLo, minZ}, c2[3]{maxX, yLo, maxZ}, c3[3]{minX, yLo, maxZ};
                const float u0[3]{minX, yHi, minZ}, u1[3]{maxX, yHi, minZ}, u2[3]{maxX, yHi, maxZ}, u3[3]{minX, yHi, maxZ};
                pushColored(scratchChunkBoundLines, t, c0, c1, 0.9f, 0.7f, 0.1f);
                pushColored(scratchChunkBoundLines, t, c1, c2, 0.9f, 0.7f, 0.1f);
                pushColored(scratchChunkBoundLines, t, c2, c3, 0.9f, 0.7f, 0.1f);
                pushColored(scratchChunkBoundLines, t, c3, c0, 0.9f, 0.7f, 0.1f);
                pushColored(scratchChunkBoundLines, t, c0, u0, 0.9f, 0.7f, 0.1f);
                pushColored(scratchChunkBoundLines, t, c2, u2, 0.9f, 0.7f, 0.1f);
                const float rCol = ((cx + cz) % 2u == 0u) ? 0.2f : 0.9f;
                const float bCol = ((cx + cz) % 2u == 0u) ? 0.9f : 0.3f;
                pushColored(scratchLodColorLines, t, u0, u1, rCol, 0.85f, bCol);
                pushColored(scratchLodColorLines, t, u1, u2, rCol, 0.85f, bCol);
            }
        }
    }
    flushScene();
}
void EmitWalkableGeometry(void*,
                          std::uint64_t sceneId,
                          const float* clipMin3,
                          const float* clipMax3,
                          Kite::SDK::NavWalkableEmitFn emit,
                          void* emitUser) {
    if(!emit||!services||sceneId==0u) return;
    struct Snapshot {
        Kite::SDK::EntityRef Entity{};
        Data TerrainData{};
        std::vector<KiteTerrain::StreamedChunkPayload> ResidentChunks;
    };
    std::vector<Snapshot> sceneTerrains;
    {
        std::lock_guard<std::mutex> lock(instancesMutex);
        for(const auto& entry : trackedInstances) {
            if(entry.Entity.Scene==sceneId && entry.Instance && entry.Instance->Valid()) {
                Snapshot s{};
                s.Entity = entry.Entity;
                if(entry.Instance->EnableStreaming) {
                    s.TerrainData.Width = entry.Instance->Width;
                    s.TerrainData.Depth = entry.Instance->Depth;
                    s.TerrainData.ChunkSize = entry.Instance->ChunkSize;
                    s.TerrainData.Spacing = entry.Instance->Spacing;
                    s.TerrainData.Elevation = entry.Instance->Elevation;
                    s.TerrainData.SurfaceTag = entry.Instance->SurfaceTag;
                    s.TerrainData.Layers = entry.Instance->Layers;
                    s.TerrainData.EnableStreaming = true;
                    const auto pgIt = g_StreamPagers.find(entry.Instance);
                    if(pgIt != g_StreamPagers.end() && pgIt->second) {
                        const std::uint32_t total = entry.Instance->ChunkCount();
                        for(std::uint32_t ci = 0u; ci < total; ++ci) {
                            if(const auto* slot = pgIt->second->GetChunkSlot(ci);
                               slot && slot->State == KiteTerrain::ChunkResidencyState::Resident) {
                                s.ResidentChunks.push_back(slot->Payload);
                            }
                        }
                    }
                } else {
                    s.TerrainData = *entry.Instance;
                }
                sceneTerrains.push_back(std::move(s));
            }
        }
    }
    const bool hasClip = clipMin3 && clipMax3;
    std::vector<float> verticesXYZ;
    std::vector<std::uint32_t> indices;
    std::vector<std::uint32_t> triSurfaceTags;
    for(const auto& item : sceneTerrains) {
        const Data& data=item.TerrainData;
        Kite::SDK::Transform t{{0.f,0.f,0.f},{1.f,0.f,0.f,0.f},{1.f,1.f,1.f}};
        (void)services->GetTransform(services->User, owner, item.Entity, &t);
        const std::uint32_t w = data.Width;
        const std::uint32_t d = data.Depth;
        const std::uint32_t step = (data.ChunkSize > 1u) ? (data.ChunkSize - 1u) : 1u;

        if(data.EnableStreaming) {
            const std::uint32_t baseTagId = ComputeSurfaceTagId(data.SurfaceTag);
            for(const auto& chunkPayload : item.ResidentChunks) {
                const std::uint32_t startX = chunkPayload.ChunkX * step;
                const std::uint32_t startZ = chunkPayload.ChunkZ * step;
                const std::uint32_t endX = std::min(startX + step, w - 1u);
                const std::uint32_t endZ = std::min(startZ + step, d - 1u);
                if(endX <= startX || endZ <= startZ || chunkPayload.LocalHeights.empty()) continue;
                const std::uint32_t nx = (endX - startX) + 1u;
                const std::uint32_t nz = (endZ - startZ) + 1u;
                const std::uint32_t side = chunkPayload.ChunkSide;
                verticesXYZ.resize(std::size_t(nx) * nz * 3u);
                float chunkMin[3]{std::numeric_limits<float>::max(), std::numeric_limits<float>::max(), std::numeric_limits<float>::max()};
                float chunkMax[3]{std::numeric_limits<float>::lowest(), std::numeric_limits<float>::lowest(), std::numeric_limits<float>::lowest()};
                for(std::uint32_t lz=0u; lz<nz; ++lz) {
                    const std::uint32_t gz = startZ + lz;
                    for(std::uint32_t lx=0u; lx<nx; ++lx) {
                        const std::uint32_t gx = startX + lx;
                        const float h = chunkPayload.LocalHeights[std::size_t(lz) * side + lx];
                        const float localPt[3]{gx * data.Spacing, data.Elevation + h, gz * data.Spacing};
                        float worldPt[3]{};
                        TransformPoint(t, localPt, worldPt);
                        const std::size_t vIdx = (std::size_t(lz) * nx + lx) * 3u;
                        verticesXYZ[vIdx + 0u] = worldPt[0];
                        verticesXYZ[vIdx + 1u] = worldPt[1];
                        verticesXYZ[vIdx + 2u] = worldPt[2];
                        for(int a=0; a<3; ++a) {
                            chunkMin[a] = std::min(chunkMin[a], worldPt[a]);
                            chunkMax[a] = std::max(chunkMax[a], worldPt[a]);
                        }
                    }
                }
                if(hasClip && (chunkMax[0] < clipMin3[0] || chunkMin[0] > clipMax3[0] ||
                               chunkMax[1] < clipMin3[1] || chunkMin[1] > clipMax3[1] ||
                               chunkMax[2] < clipMin3[2] || chunkMin[2] > clipMax3[2])) {
                    continue;
                }
                indices.clear();
                triSurfaceTags.clear();
                const std::uint32_t qSide = side - 1u;
                for(std::uint32_t lz=0u; lz+1u<nz; ++lz) {
                    for(std::uint32_t lx=0u; lx+1u<nx; ++lx) {
                        const std::size_t hIdx = std::size_t(lz) * qSide + lx;
                        if(hIdx < chunkPayload.LocalHoles.size() && chunkPayload.LocalHoles[hIdx] != 0u) continue;
                        const std::uint32_t i00 = lz * nx + lx;
                        const std::uint32_t i10 = i00 + 1u;
                        const std::uint32_t i01 = i00 + nx;
                        const std::uint32_t i11 = i01 + 1u;
                        indices.push_back(i00); indices.push_back(i01); indices.push_back(i10);
                        indices.push_back(i10); indices.push_back(i01); indices.push_back(i11);
                        triSurfaceTags.push_back(baseTagId);
                        triSurfaceTags.push_back(baseTagId);
                    }
                }
                if(indices.empty()) continue;
                Kite::SDK::NavTriangleChunkPOD chunk{};
                chunk.StructSize = sizeof(chunk);
                chunk.Version = Kite::SDK::Version;
                chunk.VerticesXYZ = verticesXYZ.data();
                chunk.VertexCount = static_cast<std::uint32_t>(nx * nz);
                chunk.Indices = indices.data();
                chunk.IndexCount = static_cast<std::uint32_t>(indices.size());
                chunk.PerTriangleSurfaceTags = triSurfaceTags.data();
                chunk.TriangleCount = static_cast<std::uint32_t>(triSurfaceTags.size());
                emit(emitUser, &chunk);
            }
            continue;
        }
        if(data.Heights.empty()) continue;

        const std::uint32_t cxCount = data.ChunksX();
        const std::uint32_t czCount = data.ChunksZ();
        const std::uint32_t quadStride = (w > 1u) ? (w - 1u) : 1u;

        for(std::uint32_t cz = 0u; cz < czCount; ++cz) {
            for(std::uint32_t cx = 0u; cx < cxCount; ++cx) {
                const std::uint32_t startX = cx * step;
                const std::uint32_t startZ = cz * step;
                const std::uint32_t endX = std::min(startX + step, w - 1u);
                const std::uint32_t endZ = std::min(startZ + step, d - 1u);
                if(endX <= startX || endZ <= startZ) continue;
                const std::uint32_t nx = (endX - startX) + 1u;
                const std::uint32_t nz = (endZ - startZ) + 1u;

                verticesXYZ.resize(std::size_t(nx) * nz * 3u);
                float chunkMin[3] = {
                    std::numeric_limits<float>::max(),
                    std::numeric_limits<float>::max(),
                    std::numeric_limits<float>::max()
                };
                float chunkMax[3] = {
                    std::numeric_limits<float>::lowest(),
                    std::numeric_limits<float>::lowest(),
                    std::numeric_limits<float>::lowest()
                };

                for(std::uint32_t lz=0; lz<nz; ++lz) {
                    const std::uint32_t gz = startZ + lz;
                    for(std::uint32_t lx=0; lx<nx; ++lx) {
                        const std::uint32_t gx = startX + lx;
                        const float localPt[3] = {
                            gx * data.Spacing,
                            data.Elevation + data.Heights[std::size_t(gz) * w + gx],
                            gz * data.Spacing
                        };
                        float worldPt[3]{};
                        TransformPoint(t, localPt, worldPt);
                        const std::size_t vIdx = (std::size_t(lz) * nx + lx) * 3u;
                        verticesXYZ[vIdx + 0u] = worldPt[0];
                        verticesXYZ[vIdx + 1u] = worldPt[1];
                        verticesXYZ[vIdx + 2u] = worldPt[2];
                        for(int axis=0; axis<3; ++axis) {
                            chunkMin[axis] = std::min(chunkMin[axis], worldPt[axis]);
                            chunkMax[axis] = std::max(chunkMax[axis], worldPt[axis]);
                        }
                    }
                }

                if(hasClip && (chunkMax[0] < clipMin3[0] || chunkMin[0] > clipMax3[0] ||
                               chunkMax[1] < clipMin3[1] || chunkMin[1] > clipMax3[1] ||
                               chunkMax[2] < clipMin3[2] || chunkMin[2] > clipMax3[2])) {
                    continue;
                }

                indices.clear();
                triSurfaceTags.clear();
                for(std::uint32_t lz=0; lz+1u<nz; ++lz) {
                    const std::uint32_t qz = startZ + lz;
                    for(std::uint32_t lx=0; lx+1u<nx; ++lx) {
                        const std::uint32_t qx = startX + lx;
                        const std::size_t holeIdx = std::size_t(qz) * quadStride + qx;
                        if(!data.HoleQuads.empty() && holeIdx < data.HoleQuads.size() && data.HoleQuads[holeIdx] != 0u) {
                            continue;
                        }
                        const std::uint32_t i00 = lz * nx + lx;
                        const std::uint32_t i10 = lz * nx + (lx + 1u);
                        const std::uint32_t i01 = (lz + 1u) * nx + lx;
                        const std::uint32_t i11 = (lz + 1u) * nx + (lx + 1u);
                        if(hasClip) {
                            const std::uint32_t cidx[4] = {i00, i10, i01, i11};
                            float cmin[3] = {verticesXYZ[i00*3+0], verticesXYZ[i00*3+1], verticesXYZ[i00*3+2]};
                            float cmax[3] = {cmin[0], cmin[1], cmin[2]};
                            for(int k=1; k<4; ++k) {
                                for(int axis=0; axis<3; ++axis) {
                                    const float val = verticesXYZ[std::size_t(cidx[k])*3u + axis];
                                    if(val < cmin[axis]) cmin[axis] = val;
                                    if(val > cmax[axis]) cmax[axis] = val;
                                }
                            }
                            if(cmax[0] < clipMin3[0] || cmin[0] > clipMax3[0] ||
                               cmax[1] < clipMin3[1] || cmin[1] > clipMax3[1] ||
                               cmax[2] < clipMin3[2] || cmin[2] > clipMax3[2]) {
                                continue;
                            }
                        }
                        const std::uint32_t tagId = KiteTerrain::SampleQuadDominantLayer(data, qx, qz).SurfaceTagId;
                        indices.push_back(i00); indices.push_back(i01); indices.push_back(i10);
                        indices.push_back(i10); indices.push_back(i01); indices.push_back(i11);
                        triSurfaceTags.push_back(tagId);
                        triSurfaceTags.push_back(tagId);
                    }
                }
                if(indices.empty()) continue;
                Kite::SDK::NavTriangleChunkPOD chunk{};
                chunk.StructSize = sizeof(chunk);
                chunk.Version = Kite::SDK::Version;
                chunk.VerticesXYZ = verticesXYZ.data();
                chunk.VertexCount = static_cast<std::uint32_t>(nx * nz);
                chunk.Indices = indices.data();
                chunk.IndexCount = static_cast<std::uint32_t>(indices.size());
                chunk.PerTriangleSurfaceTags = triSurfaceTags.data();
                chunk.TriangleCount = static_cast<std::uint32_t>(triSurfaceTags.size());
                emit(emitUser, &chunk);
            }
        }
    }
}

void NotifyTerrainModified(const Data& data,
                           const float localMin3[3],
                           const float localMax3[3],
                           std::uint32_t modMask) {
    if(data.SceneId == 0u || modMask == 0u) return;
    Kite::SDK::Transform t{{0.f,0.f,0.f},{1.f,0.f,0.f,0.f},{1.f,1.f,1.f}};
    if(services && services->GetTransform && data.EntityId != 0u) {
        (void)services->GetTransform(services->User, owner, {data.SceneId, data.EntityId}, &t);
    }
    float worldMin[3]{std::numeric_limits<float>::max(), std::numeric_limits<float>::max(), std::numeric_limits<float>::max()};
    float worldMax[3]{std::numeric_limits<float>::lowest(), std::numeric_limits<float>::lowest(), std::numeric_limits<float>::lowest()};
    for(int ix = 0; ix < 2; ++ix) {
        for(int iy = 0; iy < 2; ++iy) {
            for(int iz = 0; iz < 2; ++iz) {
                const float corner[3]{
                    ix ? localMax3[0] : localMin3[0],
                    iy ? localMax3[1] : localMin3[1],
                    iz ? localMax3[2] : localMin3[2]
                };
                float worldCorner[3]{};
                TransformPoint(t, corner, worldCorner);
                for(int a = 0; a < 3; ++a) {
                    worldMin[a] = std::min(worldMin[a], worldCorner[a]);
                    worldMax[a] = std::max(worldMax[a], worldCorner[a]);
                }
            }
        }
    }
    if((modMask & 0x3u) != 0u && navService && navService->InvalidateWalkableBounds) {
        navService->InvalidateWalkableBounds(navService->User, owner, data.SceneId, worldMin, worldMax);
    }
    if(busService && busService->PublishPluginEvent) {
        Kite::SDK::Contracts::TerrainModifiedEventV1 evt{};
        evt.StructSize = sizeof(evt);
        evt.Version = Kite::SDK::Version;
        evt.SceneId = data.SceneId;
        std::memcpy(evt.BoundsMin, worldMin, sizeof(evt.BoundsMin));
        std::memcpy(evt.BoundsMax, worldMax, sizeof(evt.BoundsMax));
        evt.ModificationMask = modMask;
        busService->PublishPluginEvent(
            busService->User, owner, data.SceneId, Kite::SDK::Contracts::kTerrainModifiedEventTopic,
            &evt, sizeof(evt));
    }
}

void NotifyTerrainModified(const Data& data,
                           const float localMin3[3],
                           const float localMax3[3],
                           std::uint32_t modMask);

void OnSplineModifiedEvent(void*,
                           std::uint64_t sceneId,
                           const char*,
                           const void* payload,
                           std::uint32_t payloadSize) {
    if (!payload || payloadSize < sizeof(Kite::SDK::Contracts::SplineModifiedEventV1) || sceneId == 0u) {
        return;
    }
    Kite::SDK::Contracts::SplineModifiedEventV1 ev{};
    std::memcpy(&ev, payload, sizeof(ev));
    if (ev.EntityId == 0u || ev.SceneId != sceneId) return;

    std::vector<Data*> matchingTerrains;
    {
        std::lock_guard<std::mutex> lock(instancesMutex);
        for (const auto& entry : trackedInstances) {
            if (entry.Entity.Scene == sceneId && entry.Instance && entry.Instance->Valid()) {
                matchingTerrains.push_back(entry.Instance);
            }
        }
    }
    for (Data* terrain : matchingTerrains) {
        float localMin[3]{0.0f, 0.0f, 0.0f};
        float localMax[3]{0.0f, 0.0f, 0.0f};
        std::uint32_t modMask = 0u;
        if (KiteTerrain::TerrainSplineCarver::RefreshLinkedSplineLayer(
                services, busService, owner, *terrain, ev.EntityId, localMin, localMax, modMask)) {
            KiteTerrain::TerrainMeshBuilder::SyncChunkMeshesAndMaterials(services, procGeoService, owner, *terrain, false);
            if (terrain->Running) {
                KiteTerrain::TerrainPhysics::SyncChunkPhysicsBodies(services, physicsService, owner, *terrain, false);
            }
            NotifyTerrainModified(*terrain, localMin, localMax, modMask);
        }
    }
}

void OnErosionCompletedMainThread(std::uint64_t sceneId,
                                  std::uint64_t entityId,
                                  const KiteTerrain::TerrainErosionOutput& output) {
    Data* found = nullptr;
    {
        std::lock_guard<std::mutex> lock(instancesMutex);
        for (const auto& entry : trackedInstances) {
            if (entry.Entity.Scene == sceneId && entry.Entity.Entity == entityId && entry.Instance) {
                found = entry.Instance;
                break;
            }
        }
    }
    if (!found) return;
    found->ErosionPending = false;
    if (output.HeightDeltas.empty()) return;

    float localMin[3]{0.0f, 0.0f, 0.0f};
    float localMax[3]{0.0f, 0.0f, 0.0f};
    if (KiteTerrain::TerrainErosion::ApplyOutputToTerrain(*found, output, localMin, localMax)) {
        KiteTerrain::TerrainMeshBuilder::SyncChunkMeshesAndMaterials(services, procGeoService, owner, *found, false);
        if (found->Running) {
            KiteTerrain::TerrainPhysics::SyncChunkPhysicsBodies(services, physicsService, owner, *found, false);
        }
        NotifyTerrainModified(*found, localMin, localMax, 0x3u);
    }
}

void MarkVertexChunksDirty(Data& data, std::uint32_t vx, std::uint32_t vz, std::uint32_t mask) {
    const std::uint32_t cxCount = data.ChunksX();
    const std::uint32_t czCount = data.ChunksZ();
    if(cxCount == 0u || czCount == 0u) return;
    const std::uint32_t step = (data.ChunkSize > 1u) ? (data.ChunkSize - 1u) : 1u;
    const std::uint32_t combined = (mask & 0x7u) | ((mask & 0x7u) << 3u);
    for(std::uint32_t cz = 0u; cz < czCount; ++cz) {
        const std::uint32_t startZ = cz * step;
        const std::uint32_t endZ = std::min(startZ + step, data.Depth - 1u);
        if(vz < startZ || vz > endZ) continue;
        for(std::uint32_t cx = 0u; cx < cxCount; ++cx) {
            const std::uint32_t startX = cx * step;
            const std::uint32_t endX = std::min(startX + step, data.Width - 1u);
            if(vx < startX || vx > endX) continue;
            const std::uint32_t idx = cz * cxCount + cx;
            if(idx < data.Chunks.size()) {
                data.Chunks[idx].DirtyFlags |= combined;
            }
        }
    }
}
}
KITE_PLUGIN_EXPORT float* kite_terrain_elevation(void* value) noexcept { return value?&static_cast<Data*>(value)->Elevation:nullptr; }
KITE_PLUGIN_EXPORT float* kite_terrain_spacing(void* value) noexcept { return value?&static_cast<Data*>(value)->Spacing:nullptr; }
KITE_PLUGIN_EXPORT bool kite_terrain_set_height(void* value, std::uint32_t x, std::uint32_t z, float height) noexcept {
    if(!value || !std::isfinite(height)) return false;
    auto& data = *static_cast<Data*>(value);
    data.EnsureRuntimeStorage(false);
    if(x >= data.Width || z >= data.Depth) return false;
    data.LayerStack.EnsureBaseCaptured(data);
    if(data.LayerStack.ActiveLayerId == 0u) {
        data.LayerStack.BaseHeights[std::size_t(z) * data.Width + x] = height;
        if(!data.LayerStack.EditLayers.empty()) {
            const std::uint32_t cxCount = data.ChunksX();
            const std::uint32_t czCount = data.ChunksZ();
            const std::uint32_t step = (data.ChunkSize > 1u) ? (data.ChunkSize - 1u) : 1u;
            std::vector<std::uint32_t> affected;
            for(std::uint32_t cz = 0u; cz < czCount; ++cz) {
                const std::uint32_t sz = cz * step, ez = std::min(sz + step, data.Depth - 1u);
                if(z < sz || z > ez) continue;
                for(std::uint32_t cx = 0u; cx < cxCount; ++cx) {
                    const std::uint32_t sx = cx * step, ex = std::min(sx + step, data.Width - 1u);
                    if(x < sx || x > ex) continue;
                    affected.push_back(cz * cxCount + cx);
                }
            }
            data.LayerStack.RecompositeChunks(data, affected);
        } else {
            data.Heights[std::size_t(z) * data.Width + x] = height;
            MarkVertexChunksDirty(data, x, z, 0x1u);
        }
        return true;
    }

    auto* activeLayer = data.LayerStack.FindLayer(data.LayerStack.ActiveLayerId);
    if(!activeLayer || activeLayer->IsLocked()) return false;
    float writeVal = height;
    if(activeLayer->BlendMode == KiteTerrain::TerrainLayerBlendMode::Add) {
        const float curTotal = data.Heights[std::size_t(z) * data.Width + x];
        const std::uint32_t cxCount = data.ChunksX();
        const std::uint32_t step = (data.ChunkSize > 1u) ? (data.ChunkSize - 1u) : 1u;
        const std::uint32_t cx = std::min(x / step, cxCount - 1u);
        const std::uint32_t cz = std::min(z / step, data.ChunksZ() - 1u);
        const std::uint32_t chunkIdx = cz * cxCount + cx;
        float prevContribution = 0.0f;
        const float opacity = std::clamp(activeLayer->Opacity, 0.0f, 1.0f);
        if(const auto it = activeLayer->HeightTiles.find(chunkIdx); it != activeLayer->HeightTiles.end()) {
            const std::size_t lIdx = static_cast<std::size_t>(z - cz * step) * data.ChunkSize + (x - cx * step);
            if(lIdx < it->second.Values.size()) {
                const std::uint8_t m = it->second.Masks.empty() ? 255u : (lIdx < it->second.Masks.size() ? it->second.Masks[lIdx] : 0u);
                prevContribution = it->second.Values[lIdx] * (static_cast<float>(m) / 255.0f) * opacity;
            }
        }
        const float baseBeforeActive = curTotal - prevContribution;
        writeVal = (opacity > 1e-5f) ? ((height - baseBeforeActive) / opacity) : 0.0f;
    }
    if(!data.LayerStack.WriteHeightDelta(data, data.LayerStack.ActiveLayerId, x, z, writeVal, 255u)) {
        return false;
    }
    const std::uint32_t cxCount = data.ChunksX();
    const std::uint32_t czCount = data.ChunksZ();
    const std::uint32_t step = (data.ChunkSize > 1u) ? (data.ChunkSize - 1u) : 1u;
    std::vector<std::uint32_t> affected;
    for(std::uint32_t cz = 0u; cz < czCount; ++cz) {
        const std::uint32_t sz = cz * step, ez = std::min(sz + step, data.Depth - 1u);
        if(z < sz || z > ez) continue;
        for(std::uint32_t cx = 0u; cx < cxCount; ++cx) {
            const std::uint32_t sx = cx * step, ex = std::min(sx + step, data.Width - 1u);
            if(x < sx || x > ex) continue;
            affected.push_back(cz * cxCount + cx);
        }
    }
    data.LayerStack.RecompositeChunks(data, affected);
    return true;
}
KITE_PLUGIN_EXPORT bool kite_terrain_set_hole(void* value, std::uint32_t qx, std::uint32_t qz, bool isHole) noexcept {
    if(!value) return false;
    auto& data = *static_cast<Data*>(value);
    data.EnsureRuntimeStorage(false);
    if(data.Width < 2u || data.Depth < 2u || qx >= data.Width - 1u || qz >= data.Depth - 1u) return false;
    data.HoleQuads[std::size_t(qz) * (data.Width - 1u) + qx] = isHole ? 1u : 0u;
    const std::uint32_t step = (data.ChunkSize > 1u) ? (data.ChunkSize - 1u) : 1u;
    const std::uint32_t cx = std::min(qx / step, data.ChunksX() - 1u);
    const std::uint32_t cz = std::min(qz / step, data.ChunksZ() - 1u);
    const std::uint32_t idx = cz * data.ChunksX() + cx;
    if(idx < data.Chunks.size()) {
        data.Chunks[idx].DirtyFlags |= (0x2u | (0x2u << 3u));
    }
    return true;
}
KITE_PLUGIN_EXPORT bool kite_terrain_set_splat_weight(void* value,
                                                      std::uint32_t chunkIdx,
                                                      std::uint32_t px,
                                                      std::uint32_t py,
                                                      std::uint32_t layerIdx,
                                                      std::uint8_t weight) noexcept {
    if(!value || layerIdx >= 8u) return false;
    auto& data = *static_cast<Data*>(value);
    data.EnsureRuntimeStorage(false);
    if(chunkIdx >= data.Chunks.size()) return false;
    const std::uint32_t res = data.SplatResolutionPerChunk;
    if(px >= res || py >= res) return false;
    auto& chunk = data.Chunks[chunkIdx];
    const std::size_t off = (std::size_t(py) * res + px) * 4u + (layerIdx % 4u);
    if(layerIdx < 4u) {
        chunk.Splat0RGBA[off] = weight;
    } else {
        chunk.Splat1RGBA[off] = weight;
    }
    chunk.DirtyFlags |= (0x4u | (0x4u << 3u));
    data.SplatsDirty = true;
    return true;
}
KITE_PLUGIN_EXPORT bool kite_terrain_set_layer_info(void* value,
                                                    std::uint32_t layerIdx,
                                                    const char* name,
                                                    const char* surfaceTag,
                                                    float r,
                                                    float g,
                                                    float b) noexcept {
    if(!value || layerIdx >= 8u) return false;
    auto& data = *static_cast<Data*>(value);
    data.EnsureRuntimeStorage(false);
    if(layerIdx >= data.Layers.size()) {
        data.Layers.resize(layerIdx + 1u);
    }
    auto& layer = data.Layers[layerIdx];
    if(name) layer.Name = name;
    if(surfaceTag) layer.SurfaceTag = surfaceTag;
    layer.GroundAlbedoRGB = {r, g, b};
    data.MaterialArraysDirty = true;
    data.MarkAllChunksDirty(0x4u);
    return true;
}
KITE_PLUGIN_EXPORT bool kite_terrain_commit_dirty(void* value, std::uint32_t modMask) noexcept {
    if(!value) return false;
    auto& data = *static_cast<Data*>(value);
    if(!data.Valid()) return false;
    const std::uint32_t cxCount = data.ChunksX();
    const std::uint32_t czCount = data.ChunksZ();
    const std::uint32_t step = (data.ChunkSize > 1u) ? (data.ChunkSize - 1u) : 1u;
    float localMin[3]{std::numeric_limits<float>::max(), std::numeric_limits<float>::max(), std::numeric_limits<float>::max()};
    float localMax[3]{std::numeric_limits<float>::lowest(), std::numeric_limits<float>::lowest(), std::numeric_limits<float>::lowest()};
    bool anyDirtyBounds = false;
    for(std::uint32_t cz = 0u; cz < czCount; ++cz) {
        for(std::uint32_t cx = 0u; cx < cxCount; ++cx) {
            const std::uint32_t idx = cz * cxCount + cx;
            if(idx >= data.Chunks.size() || (data.Chunks[idx].DirtyFlags & 0x3Fu) == 0u) continue;
            const std::uint32_t startX = cx * step;
            const std::uint32_t startZ = cz * step;
            const std::uint32_t endX = std::min(startX + step, data.Width - 1u);
            const std::uint32_t endZ = std::min(startZ + step, data.Depth - 1u);
            localMin[0] = std::min(localMin[0], float(startX) * data.Spacing);
            localMax[0] = std::max(localMax[0], float(endX) * data.Spacing);
            localMin[2] = std::min(localMin[2], float(startZ) * data.Spacing);
            localMax[2] = std::max(localMax[2], float(endZ) * data.Spacing);
            for(std::uint32_t gz = startZ; gz <= endZ; ++gz) {
                for(std::uint32_t gx = startX; gx <= endX; ++gx) {
                    const float h = data.Elevation + data.Heights[std::size_t(gz) * data.Width + gx];
                    localMin[1] = std::min(localMin[1], h);
                    localMax[1] = std::max(localMax[1], h);
                }
            }
            anyDirtyBounds = true;
        }
    }
    if(!anyDirtyBounds) {
        localMin[0] = 0.0f; localMin[1] = data.Elevation + data.MinHeight; localMin[2] = 0.0f;
        localMax[0] = float(data.Width > 0u ? data.Width - 1u : 0u) * data.Spacing;
        localMax[1] = data.Elevation + data.MaxHeight;
        localMax[2] = float(data.Depth > 0u ? data.Depth - 1u : 0u) * data.Spacing;
    }
    KiteTerrain::TerrainMeshBuilder::SyncChunkMeshesAndMaterials(services, procGeoService, owner, data, false);
    if(data.Running) {
        KiteTerrain::TerrainPhysics::SyncChunkPhysicsBodies(services, physicsService, owner, data, false);
    }
    const std::uint32_t effectiveMask = (modMask != 0u) ? modMask : 0x7u;
    NotifyTerrainModified(data, localMin, localMax, effectiveMask);
    return true;
}
KITE_PLUGIN_EXPORT bool kite_terrain_save_ktdc(void* value, const char* projectRelPath) noexcept {
    if(!value || !projectRelPath || projectRelPath[0] == '\0' || !assetIOService) return false;
    auto& data = *static_cast<Data*>(value);
    if(!KiteTerrain::TerrainContainer::SaveToVfsProject(projectRelPath, data, assetIOService, owner)) {
        return false;
    }
    data.DataPath = projectRelPath;
    return true;
}
KITE_PLUGIN_EXPORT bool kite_terrain_load_ktdc(void* value, const char* virtualPath) noexcept {
    if(!value || !virtualPath || virtualPath[0] == '\0' || !assetIOService) return false;
    auto& data = *static_cast<Data*>(value);
    if(!KiteTerrain::TerrainContainer::LoadFromVfs(virtualPath, assetIOService, owner, data)) {
        return false;
    }
    data.DataPath = virtualPath;
    data.MaterialArraysDirty = true;
    data.MarkAllChunksDirty(0x7u);
    return kite_terrain_commit_dirty(value, 0x7u);
}
KITE_PLUGIN_EXPORT std::uint32_t kite_terrain_get_chunk_count(const void* value) noexcept {
    return value ? static_cast<const Data*>(value)->ChunkCount() : 0u;
}
KITE_PLUGIN_EXPORT bool kite_terrain_get_dimensions(const void* value,
                                                    std::uint32_t* outWidth,
                                                    std::uint32_t* outDepth,
                                                    std::uint32_t* outChunkSize,
                                                    std::uint32_t* outSplatRes,
                                                    std::uint32_t* outLayerCount,
                                                    float* outSpacing,
                                                    float* outElevation) noexcept {
    if(!value) return false;
    const auto& data = *static_cast<const Data*>(value);
    if(outWidth) *outWidth = data.Width;
    if(outDepth) *outDepth = data.Depth;
    if(outChunkSize) *outChunkSize = data.ChunkSize;
    if(outSplatRes) *outSplatRes = data.SplatResolutionPerChunk;
    if(outLayerCount) *outLayerCount = static_cast<std::uint32_t>(data.Layers.size());
    if(outSpacing) *outSpacing = data.Spacing;
    if(outElevation) *outElevation = data.Elevation;
    return true;
}
KITE_PLUGIN_EXPORT bool kite_terrain_get_height(const void* value, std::uint32_t x, std::uint32_t z, float* outHeight) noexcept {
    if(!value || !outHeight) return false;
    const auto& data = *static_cast<const Data*>(value);
    if(x >= data.Width || z >= data.Depth || data.Heights.size() != std::size_t(data.Width) * data.Depth) return false;
    *outHeight = data.Heights[std::size_t(z) * data.Width + x];
    return true;
}
KITE_PLUGIN_EXPORT bool kite_terrain_get_hole(const void* value, std::uint32_t qx, std::uint32_t qz, bool* outHole) noexcept {
    if(!value || !outHole) return false;
    const auto& data = *static_cast<const Data*>(value);
    if(data.Width < 2u || data.Depth < 2u || qx >= data.Width - 1u || qz >= data.Depth - 1u) return false;
    const std::size_t idx = std::size_t(qz) * (data.Width - 1u) + qx;
    *outHole = (!data.HoleQuads.empty() && idx < data.HoleQuads.size() && data.HoleQuads[idx] != 0u);
    return true;
}
KITE_PLUGIN_EXPORT bool kite_terrain_get_splat_pixel(const void* value,
                                                    std::uint32_t chunkIdx,
                                                    std::uint32_t px,
                                                    std::uint32_t py,
                                                    std::uint8_t* outWeights8) noexcept {
    if(!value || !outWeights8) return false;
    const auto& data = *static_cast<const Data*>(value);
    if(chunkIdx >= data.Chunks.size()) return false;
    const std::uint32_t res = data.SplatResolutionPerChunk;
    if(px >= res || py >= res) return false;
    const auto& c = data.Chunks[chunkIdx];
    const std::size_t base = (std::size_t(py) * res + px) * 4u;
    if(c.Splat0RGBA.size() < base + 4u || c.Splat1RGBA.size() < base + 4u) return false;
    std::memcpy(outWeights8, c.Splat0RGBA.data() + base, 4u);
    std::memcpy(outWeights8 + 4u, c.Splat1RGBA.data() + base, 4u);
    return true;
}
KITE_PLUGIN_EXPORT bool kite_terrain_set_splat_pixel(void* value,
                                                    std::uint32_t chunkIdx,
                                                    std::uint32_t px,
                                                    std::uint32_t py,
                                                    const std::uint8_t* weights8) noexcept {
    if(!value || !weights8) return false;
    auto& data = *static_cast<Data*>(value);
    data.EnsureRuntimeStorage(false);
    if(chunkIdx >= data.Chunks.size()) return false;
    const std::uint32_t res = data.SplatResolutionPerChunk;
    if(px >= res || py >= res) return false;
    if(data.LayerStack.ActiveLayerId != 0u) {
        if(!data.LayerStack.WriteSplatDelta(data, data.LayerStack.ActiveLayerId, chunkIdx, px, py, weights8, 255u)) {
            return false;
        }
        data.LayerStack.RecompositeChunks(data, {chunkIdx});
        return true;
    }
    auto& c = data.Chunks[chunkIdx];
    const std::size_t base = (std::size_t(py) * res + px) * 4u;
    std::memcpy(c.Splat0RGBA.data() + base, weights8, 4u);
    std::memcpy(c.Splat1RGBA.data() + base, weights8 + 4u, 4u);
    if(chunkIdx < data.LayerStack.BaseSplat0.size() && data.LayerStack.BaseSplat0[chunkIdx].size() == c.Splat0RGBA.size()) {
        std::memcpy(data.LayerStack.BaseSplat0[chunkIdx].data() + base, weights8, 4u);
    }
    if(chunkIdx < data.LayerStack.BaseSplat1.size() && data.LayerStack.BaseSplat1[chunkIdx].size() == c.Splat1RGBA.size()) {
        std::memcpy(data.LayerStack.BaseSplat1[chunkIdx].data() + base, weights8 + 4u, 4u);
    }
    c.DirtyFlags |= (0x4u | (0x4u << 3u));
    data.SplatsDirty = true;
    return true;
}
KITE_PLUGIN_EXPORT bool kite_terrain_get_layer_rules(const void* value,
                                                    std::uint32_t layerIdx,
                                                    float* outSlopeMinDeg,
                                                    float* outSlopeMaxDeg,
                                                    float* outHeightMin,
                                                    float* outHeightMax) noexcept {
    if(!value) return false;
    const auto& data = *static_cast<const Data*>(value);
    if(layerIdx >= data.Layers.size()) return false;
    const auto& l = data.Layers[layerIdx];
    if(outSlopeMinDeg) *outSlopeMinDeg = l.SlopeMinDeg;
    if(outSlopeMaxDeg) *outSlopeMaxDeg = l.SlopeMaxDeg;
    if(outHeightMin) *outHeightMin = l.HeightMin;
    if(outHeightMax) *outHeightMax = l.HeightMax;
    return true;
}
KITE_PLUGIN_EXPORT bool kite_terrain_set_layer_rules(void* value,
                                                    std::uint32_t layerIdx,
                                                    float slopeMinDeg,
                                                    float slopeMaxDeg,
                                                    float heightMin,
                                                    float heightMax) noexcept {
    if(!value || layerIdx >= 8u) return false;
    auto& data = *static_cast<Data*>(value);
    data.EnsureRuntimeStorage(false);
    if(layerIdx >= data.Layers.size()) data.Layers.resize(layerIdx + 1u);
    auto& l = data.Layers[layerIdx];
    l.SlopeMinDeg = slopeMinDeg;
    l.SlopeMaxDeg = slopeMaxDeg;
    l.HeightMin = heightMin;
    l.HeightMax = heightMax;
    return true;
}
KITE_PLUGIN_EXPORT bool kite_terrain_sync_preview_dirty(void* value) noexcept {
    if(!value) return false;
    auto& data = *static_cast<Data*>(value);
    if(!data.Valid()) return false;
    KiteTerrain::TerrainMeshBuilder::SyncChunkMeshesAndMaterials(services, procGeoService, owner, data, false);
    return true;
}
KITE_PLUGIN_EXPORT bool kite_terrain_commit_bounds(void* value,
                                                   const float* localMin3,
                                                   const float* localMax3,
                                                   std::uint32_t modMask) noexcept {
    if(!value) return false;
    auto& data = *static_cast<Data*>(value);
    if(!data.Valid()) return false;
    KiteTerrain::TerrainMeshBuilder::SyncChunkMeshesAndMaterials(services, procGeoService, owner, data, false);
    if(data.Running) {
        KiteTerrain::TerrainPhysics::SyncChunkPhysicsBodies(services, physicsService, owner, data, false);
    }
    const std::uint32_t effectiveMask = (modMask != 0u) ? modMask : 0x7u;
    if(localMin3 && localMax3) {
        NotifyTerrainModified(data, localMin3, localMax3, effectiveMask);
    } else {
        const float defMin[3]{0.0f, data.Elevation + data.MinHeight, 0.0f};
        const float defMax[3]{
            float(data.Width > 0u ? data.Width - 1u : 0u) * data.Spacing,
            data.Elevation + data.MaxHeight,
            float(data.Depth > 0u ? data.Depth - 1u : 0u) * data.Spacing
        };
        NotifyTerrainModified(data, defMin, defMax, effectiveMask);
    }
    return true;
}
KITE_PLUGIN_EXPORT void* kite_terrain_carve_spline(void* value,
                                                   std::uint64_t splineEntityId,
                                                   float embankmentWidth,
                                                   std::int32_t roadLayerIndex,
                                                   float heightOffset) noexcept {
    if(!value) return nullptr;
    auto& data = *static_cast<Data*>(value);
    auto snap = std::make_unique<KiteTerrain::SplineCarveUndoSnapshot>();
    KiteTerrain::SplineCarveSettings cfg{embankmentWidth, roadLayerIndex, heightOffset};
    if(!KiteTerrain::TerrainSplineCarver::CarveSplineIntoTerrain(
            services, busService, owner, data, splineEntityId, cfg, *snap)) {
        return nullptr;
    }
    KiteTerrain::TerrainMeshBuilder::SyncChunkMeshesAndMaterials(services, procGeoService, owner, data, false);
    if(data.Running) {
        KiteTerrain::TerrainPhysics::SyncChunkPhysicsBodies(services, physicsService, owner, data, false);
    }
    NotifyTerrainModified(data, snap->BoundsMin, snap->BoundsMax, snap->ModificationMask);
    return snap.release();
}
KITE_PLUGIN_EXPORT void* kite_terrain_carve_junction(void* value,
                                                     std::uint64_t junctionEntityId,
                                                     float embankmentWidth,
                                                     std::int32_t roadLayerIndex,
                                                     float heightOffset) noexcept {
    if(!value) return nullptr;
    auto& data = *static_cast<Data*>(value);
    auto snap = std::make_unique<KiteTerrain::SplineCarveUndoSnapshot>();
    KiteTerrain::SplineCarveSettings cfg{embankmentWidth, roadLayerIndex, heightOffset};
    if(!KiteTerrain::TerrainSplineCarver::CarveJunctionIntoTerrain(
            services, busService, owner, data, junctionEntityId, cfg, *snap)) {
        return nullptr;
    }
    KiteTerrain::TerrainMeshBuilder::SyncChunkMeshesAndMaterials(services, procGeoService, owner, data, false);
    if(data.Running) {
        KiteTerrain::TerrainPhysics::SyncChunkPhysicsBodies(services, physicsService, owner, data, false);
    }
    NotifyTerrainModified(data, snap->BoundsMin, snap->BoundsMax, snap->ModificationMask);
    return snap.release();
}
KITE_PLUGIN_EXPORT bool kite_terrain_carve_undo_apply(void* value, void* snapshotPtr, bool redo) noexcept {
    if(!value || !snapshotPtr) return false;
    auto& data = *static_cast<Data*>(value);
    auto* snap = static_cast<KiteTerrain::SplineCarveUndoSnapshot*>(snapshotPtr);
    if(!snap->Apply(data, redo)) return false;
    KiteTerrain::TerrainMeshBuilder::SyncChunkMeshesAndMaterials(services, procGeoService, owner, data, false);
    if(data.Running) {
        KiteTerrain::TerrainPhysics::SyncChunkPhysicsBodies(services, physicsService, owner, data, false);
    }
    NotifyTerrainModified(data, snap->BoundsMin, snap->BoundsMax, snap->ModificationMask);
    return true;
}
KITE_PLUGIN_EXPORT void kite_terrain_carve_undo_destroy(void* snapshotPtr) noexcept {
    delete static_cast<KiteTerrain::SplineCarveUndoSnapshot*>(snapshotPtr);
}
KITE_PLUGIN_EXPORT std::uint32_t kite_terrain_carve_undo_bytes(const void* snapshotPtr) noexcept {
    return snapshotPtr ? static_cast<const KiteTerrain::SplineCarveUndoSnapshot*>(snapshotPtr)->EstimatedBytes() : 0u;
}

KITE_PLUGIN_EXPORT std::uint32_t kite_terrain_layer_create(void* value,
                                                           const char* name,
                                                           std::uint8_t kind,
                                                           std::uint8_t blendMode,
                                                           float opacity) noexcept {
    if(!value) return 0u;
    auto& data = *static_cast<Data*>(value);
    data.EnsureRuntimeStorage(false);
    data.LayerStack.EnsureBaseCaptured(data);
    const auto k = static_cast<KiteTerrain::TerrainEditLayerKind>(std::min<std::uint8_t>(kind, 4u));
    const auto bm = static_cast<KiteTerrain::TerrainLayerBlendMode>(std::min<std::uint8_t>(blendMode, 3u));
    return data.LayerStack.CreateLayer(name, k, bm, opacity, 0u);
}

KITE_PLUGIN_EXPORT bool kite_terrain_layer_remove(void* value, std::uint32_t layerId) noexcept {
    if(!value) return false;
    auto& data = *static_cast<Data*>(value);
    const auto* existing = data.LayerStack.FindLayer(layerId);
    if(!existing || existing->IsLocked()) return false;
    const auto affected = data.LayerStack.CollectLayerAffectedChunks(data, *existing);
    if(!data.LayerStack.RemoveLayer(layerId)) return false;
    data.LayerStack.RecompositeChunks(data, affected);
    return true;
}

KITE_PLUGIN_EXPORT std::uint32_t kite_terrain_layer_count(const void* value) noexcept {
    return value ? static_cast<std::uint32_t>(static_cast<const Data*>(value)->LayerStack.EditLayers.size()) : 0u;
}

KITE_PLUGIN_EXPORT bool kite_terrain_layer_get_info(const void* value,
                                                    std::uint32_t index,
                                                    std::uint32_t* outId,
                                                    std::uint8_t* outKind,
                                                    std::uint8_t* outBlend,
                                                    float* outOpacity,
                                                    std::uint32_t* outFlags,
                                                    std::uint64_t* outSplineId,
                                                    char* outName,
                                                    std::uint32_t nameCap) noexcept {
    if(!value) return false;
    const auto& layers = static_cast<const Data*>(value)->LayerStack.EditLayers;
    if(index >= layers.size()) return false;
    const auto& l = layers[index];
    if(outId) *outId = l.LayerId;
    if(outKind) *outKind = static_cast<std::uint8_t>(l.Kind);
    if(outBlend) *outBlend = static_cast<std::uint8_t>(l.BlendMode);
    if(outOpacity) *outOpacity = l.Opacity;
    if(outFlags) *outFlags = l.Flags;
    if(outSplineId) *outSplineId = l.LinkedSplineUUID;
    if(outName && nameCap > 0u) {
        const std::size_t n = std::min<std::size_t>(l.Name.size(), nameCap - 1u);
        if(n > 0u) std::memcpy(outName, l.Name.data(), n);
        outName[n] = '\0';
    }
    return true;
}

KITE_PLUGIN_EXPORT bool kite_terrain_layer_set_props(void* value,
                                                     std::uint32_t layerId,
                                                     std::uint8_t blendMode,
                                                     float opacity,
                                                     std::uint32_t flags) noexcept {
    if(!value) return false;
    auto& data = *static_cast<Data*>(value);
    auto* l = data.LayerStack.FindLayer(layerId);
    if(!l) return false;
    l->BlendMode = static_cast<KiteTerrain::TerrainLayerBlendMode>(std::min<std::uint8_t>(blendMode, 3u));
    l->Opacity = std::clamp(opacity, 0.0f, 1.0f);
    l->Flags = flags;
    data.LayerStack.RecompositeAll(data);
    return true;
}

KITE_PLUGIN_EXPORT bool kite_terrain_layer_set_active(void* value, std::uint32_t layerId) noexcept {
    if(!value) return false;
    auto& data = *static_cast<Data*>(value);
    data.LayerStack.EnsureBaseCaptured(data);
    if(layerId != 0u && !data.LayerStack.FindLayer(layerId)) return false;
    data.LayerStack.ActiveLayerId = layerId;
    return true;
}

KITE_PLUGIN_EXPORT std::uint32_t kite_terrain_layer_get_active(const void* value) noexcept {
    return value ? static_cast<const Data*>(value)->LayerStack.ActiveLayerId : 0u;
}

KITE_PLUGIN_EXPORT bool kite_terrain_layer_move(void* value, std::uint32_t layerId, std::uint32_t newIndex) noexcept {
    if(!value) return false;
    auto& data = *static_cast<Data*>(value);
    if(!data.LayerStack.MoveLayerOrder(layerId, newIndex)) return false;
    data.LayerStack.RecompositeAll(data);
    return true;
}

KITE_PLUGIN_EXPORT bool kite_terrain_layer_write_height(void* value,
                                                        std::uint32_t layerId,
                                                        std::uint32_t x,
                                                        std::uint32_t z,
                                                        float val,
                                                        std::uint8_t mask) noexcept {
    if(!value) return false;
    auto& data = *static_cast<Data*>(value);
    if(!data.LayerStack.WriteHeightDelta(data, layerId, x, z, val, mask)) return false;
    const std::uint32_t cxCount = data.ChunksX();
    const std::uint32_t czCount = data.ChunksZ();
    const std::uint32_t step = (data.ChunkSize > 1u) ? (data.ChunkSize - 1u) : 1u;
    std::vector<std::uint32_t> affected;
    for(std::uint32_t cz = 0u; cz < czCount; ++cz) {
        const std::uint32_t sz = cz * step, ez = std::min(sz + step, data.Depth - 1u);
        if(z < sz || z > ez) continue;
        for(std::uint32_t cx = 0u; cx < cxCount; ++cx) {
            const std::uint32_t sx = cx * step, ex = std::min(sx + step, data.Width - 1u);
            if(x < sx || x > ex) continue;
            affected.push_back(cz * cxCount + cx);
        }
    }
    data.LayerStack.RecompositeChunks(data, affected);
    return true;
}

KITE_PLUGIN_EXPORT bool kite_terrain_layer_recomposite_all(void* value) noexcept {
    if(!value) return false;
    auto& data = *static_cast<Data*>(value);
    data.LayerStack.RecompositeAll(data);
    KiteTerrain::TerrainMeshBuilder::SyncChunkMeshesAndMaterials(services, procGeoService, owner, data, false);
    if(data.Running) {
        KiteTerrain::TerrainPhysics::SyncChunkPhysicsBodies(services, physicsService, owner, data, false);
    }
    return true;
}

KITE_PLUGIN_EXPORT bool kite_terrain_run_erosion_async(void* value,
                                                       std::uint32_t seed,
                                                       std::uint32_t hydraulicDroplets,
                                                       std::uint32_t thermalIterations,
                                                       float talusAngleDeg) noexcept {
    if(!value) return false;
    auto& data = *static_cast<Data*>(value);
    KiteTerrain::TerrainErosionParams params{};
    params.Seed = seed;
    params.HydraulicDroplets = hydraulicDroplets;
    params.ThermalIterations = thermalIterations;
    params.TalusAngleDeg = talusAngleDeg;
    return KiteTerrain::TerrainErosion::SubmitAsync(
        services, owner, data, params, &OnErosionCompletedMainThread);
}

KITE_PLUGIN_EXPORT bool kite_terrain_is_erosion_pending(const void* value) noexcept {
    return value ? static_cast<const Data*>(value)->ErosionPending : false;
}

KITE_PLUGIN_EXPORT std::uint32_t kite_terrain_get_erosion_masks(const void* value,
                                                                std::uint8_t* outFlowR8,
                                                                std::uint8_t* outDepositR8,
                                                                std::uint32_t maxPixels) noexcept {
    if(!value) return 0u;
    const auto& data = *static_cast<const Data*>(value);
    const std::size_t expected = static_cast<std::size_t>(data.Width) * data.Depth;
    if(data.ErosionFlowMask.size() != expected || data.ErosionDepositionMask.size() != expected || expected == 0u) {
        return 0u;
    }
    const std::uint32_t toCopy = static_cast<std::uint32_t>(std::min<std::size_t>(expected, maxPixels));
    if(outFlowR8 && toCopy > 0u) std::memcpy(outFlowR8, data.ErosionFlowMask.data(), toCopy);
    if(outDepositR8 && toCopy > 0u) std::memcpy(outDepositR8, data.ErosionDepositionMask.data(), toCopy);
    return static_cast<std::uint32_t>(expected);
}
KITE_PLUGIN_EXPORT bool kite_terrain_configure_streaming(void* value,
                                                         bool enabled,
                                                         float streamInRadius,
                                                         float streamOutRadius,
                                                         std::uint64_t ramBudgetBytes,
                                                         std::uint64_t vramBudgetBytes,
                                                         std::uint32_t maxConcurrentLoads) noexcept {
    if(!value) return false;
    auto& data = *static_cast<Data*>(value);
    data.EnableStreaming = enabled;
    data.StreamInRadius = std::max(16.0f, streamInRadius);
    data.StreamOutRadius = std::max(data.StreamInRadius, streamOutRadius);
    data.StreamRamBudgetBytes = ramBudgetBytes;
    data.StreamVramBudgetBytes = vramBudgetBytes;
    data.StreamMaxConcurrentLoads = std::clamp(maxConcurrentLoads, 1u, 16u);
    if(enabled) {
        auto* pager = GetOrCreateStreamPager(data);
        KiteTerrain::TerrainStreamingConfig cfg{};
        cfg.Enabled = true;
        cfg.StreamInRadius = data.StreamInRadius;
        cfg.StreamOutRadius = data.StreamOutRadius;
        cfg.RamBudgetBytes = data.StreamRamBudgetBytes;
        cfg.VramBudgetBytes = data.StreamVramBudgetBytes;
        cfg.MaxConcurrentLoads = data.StreamMaxConcurrentLoads;
        pager->Configure(cfg);
    } else if(auto it = g_StreamPagers.find(&data); it != g_StreamPagers.end()) {
        it->second->Shutdown(procGeoService, simScaleService, owner, data);
        g_StreamPagers.erase(it);
    }
    return true;
}
KITE_PLUGIN_EXPORT bool kite_terrain_tick_streaming(void* value, float obsX, float obsY, float obsZ) noexcept {
    if(!value) return false;
    auto& data = *static_cast<Data*>(value);
    if(!data.EnableStreaming) return false;
    auto* pager = GetOrCreateStreamPager(data);
    Kite::SDK::Transform xf{{0,0,0},{1,0,0,0},{1,1,1}};
    if(services && services->GetTransform && data.SceneId != 0u && data.EntityId != 0u) {
        (void)services->GetTransform(services->User, owner, {data.SceneId, data.EntityId}, &xf);
    }
    const float obsPos[3]{obsX, obsY, obsZ};
    pager->Tick(services, procGeoService, simScaleService, assetIOService, owner, data, xf, obsPos,
                MakeStreamingMountCallback(data), MakeStreamingEvictCallback(data));
    return true;
}
KITE_PLUGIN_EXPORT bool kite_terrain_get_streaming_stats(const void* value,
                                                         KiteTerrain::TerrainStreamingStats* outStats) noexcept {
    if(!value || !outStats) return false;
    auto* data = const_cast<Data*>(static_cast<const Data*>(value));
    const auto it = g_StreamPagers.find(data);
    if(it == g_StreamPagers.end()) {
        *outStats = {};
        return false;
    }
    *outStats = it->second->GetStats();
    return true;
}

KITE_PLUGIN_EXPORT bool kite_terrain_save_with_hlod(void* value, const char* projectRelativePath) noexcept {
    if(!value || !projectRelativePath || !assetIOService || owner == 0u) return false;
    auto& data = *static_cast<Data*>(value);
    return KiteTerrain::TerrainContainer::SaveToVfsProjectWithHlod(
        projectRelativePath, data, assetIOService, owner);
}
#if defined(KITE_PLUGIN_DESCRIPTOR) && defined(KITE_PLUGIN_ID) && defined(KITE_PLUGIN_MODULE_NAME)
KITE_PLUGIN_DESCRIPTOR(KITE_PLUGIN_ID,KITE_PLUGIN_MODULE_NAME)
#endif
KITE_PLUGIN_EXPORT bool kite_plugin_start(const Kite::PluginRuntime::PluginHostApi* host) noexcept {
    try {
        if(!host||host->struct_size!=sizeof(*host)||host->abi_version!=Kite::PluginRuntime::kPluginAbiVersion||!host->get_service) return false;
        services=static_cast<const Kite::SDK::RuntimeServices*>(host->get_service(host->user_data,Kite::SDK::RuntimeService,sizeof(Kite::SDK::RuntimeServices)));
        if(!services||services!=KiteRuntimeHost_GetV1()) return false;
        owner=host->owner_id;
        procGeoService=static_cast<const Kite::SDK::ProceduralGeometryService*>(
            host->get_service(host->user_data,Kite::SDK::ProceduralGeometryServiceId,sizeof(Kite::SDK::ProceduralGeometryService)));
        physicsService=static_cast<const Kite::SDK::PhysicsService*>(
            host->get_service(host->user_data,Kite::SDK::PhysicsServiceId,sizeof(Kite::SDK::PhysicsService)));
        assetIOService=static_cast<const Kite::SDK::AssetIOService*>(
            host->get_service(host->user_data,Kite::SDK::AssetIOServiceId,sizeof(Kite::SDK::AssetIOService)));
        simScaleService=static_cast<const Kite::SDK::SimulationScaleService*>(
            host->get_service(host->user_data,Kite::SDK::SimulationScaleServiceId,sizeof(Kite::SDK::SimulationScaleService)));
        Kite::SDK::ComponentType type{};
        type.StructSize=sizeof(type); type.TypeId="kite.terrain/Terrain"; type.Schema=2; type.Required=true;
        type.Create=Create; type.Destroy=Destroy; type.Serialize=Serialize; type.Clone=Clone; type.Start=Start; type.Stop=Stop; type.Update=Update; type.UpdateBatch=UpdateBatch;
        if(!services->RegisterComponent(services->User,owner,&type)) return false;
        navService=static_cast<const Kite::SDK::NavigationService*>(
            host->get_service(host->user_data,Kite::SDK::NavigationServiceId,sizeof(Kite::SDK::NavigationService)));
        if(navService && navService->RegisterWalkableGeometryProvider) {
            navService->RegisterWalkableGeometryProvider(
                navService->User, owner, kTerrainWalkableProviderId, &EmitWalkableGeometry, nullptr);
        }
        worldQueryService=static_cast<const Kite::SDK::WorldQueryService*>(
            host->get_service(host->user_data,Kite::SDK::WorldQueryServiceId,sizeof(Kite::SDK::WorldQueryService)));
        if(worldQueryService && worldQueryService->RegisterTerrainSurfaceProvider) {
            worldQueryService->RegisterTerrainSurfaceProvider(
                worldQueryService->User, owner, kTerrainWorldQueryProviderId, &WorldQuerySampleTerrain, nullptr);
        }
        busService=static_cast<const Kite::SDK::PluginBusService*>(
            host->get_service(host->user_data,Kite::SDK::PluginBusServiceId,sizeof(Kite::SDK::PluginBusService)));
        if(busService && busService->RegisterPluginInterface) {
            busService->RegisterPluginInterface(
                busService->User, owner, Kite::SDK::Contracts::kTerrainSurfaceInterfaceV1,
                &g_TerrainSurfaceInterface, sizeof(g_TerrainSurfaceInterface));
            busService->RegisterPluginInterface(
                busService->User, owner, Kite::SDK::Contracts::kTerrainFlowmapInterfaceV1,
                &g_TerrainFlowmapInterface, sizeof(g_TerrainFlowmapInterface));
        }
        if(busService && busService->SubscribePluginEvent) {
            (void)busService->SubscribePluginEvent(
                busService->User, owner, Kite::SDK::Contracts::kSplineModifiedEventTopic,
                &OnSplineModifiedEvent, nullptr, &splineModifiedSubId);
        }
        return true;
    } catch(...) { return false; }
}
KITE_PLUGIN_EXPORT void kite_plugin_stop() noexcept {
    if(busService && busService->UnsubscribePluginEvent && splineModifiedSubId!=0u && owner!=0u) {
        busService->UnsubscribePluginEvent(busService->User, owner, splineModifiedSubId);
        splineModifiedSubId = 0u;
    }
    if(busService && busService->UnregisterPluginInterface && owner!=0u) {
        busService->UnregisterPluginInterface(busService->User, owner, Kite::SDK::Contracts::kTerrainFlowmapInterfaceV1);
        busService->UnregisterPluginInterface(busService->User, owner, Kite::SDK::Contracts::kTerrainSurfaceInterfaceV1);
    }
    if(worldQueryService && worldQueryService->UnregisterTerrainSurfaceProvider && owner!=0u) {
        worldQueryService->UnregisterTerrainSurfaceProvider(worldQueryService->User, owner, kTerrainWorldQueryProviderId);
    }
    if(navService && navService->UnregisterWalkableGeometryProvider && owner!=0u) {
        navService->UnregisterWalkableGeometryProvider(navService->User, owner, kTerrainWalkableProviderId);
    }
    {
        for(auto& [ptr, pager] : g_StreamPagers) {
            if(ptr && pager) {
                pager->Shutdown(procGeoService, simScaleService, owner, *ptr, MakeStreamingEvictCallback(*ptr));
            }
        }
        g_StreamPagers.clear();
    }
    {
        std::lock_guard<std::mutex> lock(instancesMutex);
        for(auto& entry : trackedInstances) {
            if(entry.Instance) {
                KiteTerrain::TerrainPhysics::DestroyPhysicsHandles(physicsService, owner, *entry.Instance);
                KiteTerrain::TerrainMeshBuilder::DestroyRenderHandles(procGeoService, owner, *entry.Instance);
            }
        }
        trackedInstances.clear();
    }
    scratchTransforms.clear(); scratchLines.clear();
    scratchChunkBoundLines.clear(); scratchLodColorLines.clear(); scratchSlopeLines.clear(); scratchStreamingRingLines.clear();
    simScaleService=nullptr; busService=nullptr; worldQueryService=nullptr; assetIOService=nullptr; physicsService=nullptr; procGeoService=nullptr; navService=nullptr; services=nullptr; owner=0;
}
