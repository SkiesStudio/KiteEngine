#include <Kite/PluginSDK.hpp>
#include <Kite/Contracts/WorldPluginContracts.hpp>
#include <KiteTerrain/NativeTerrain.hpp>
#include <KiteTerrain/TerrainContainer.hpp>
#include <KiteTerrain/TerrainHeightmapIO.hpp>
#include <KiteTerrain/TerrainMeshBuilder.hpp>
#include <KiteTerrain/TerrainQuery.hpp>
#include <algorithm>
#include <cmath>
#include <memory>
#include <mutex>
#include <string_view>
#include <utility>
#include <vector>
namespace {
using Data=KiteTerrain::NativeTerrain;
const Kite::SDK::RuntimeServices* services=nullptr;
const Kite::SDK::ProceduralGeometryService* procGeoService=nullptr;
const Kite::SDK::NavigationService* navService=nullptr;
const Kite::SDK::AssetIOService* assetIOService=nullptr;
const Kite::SDK::WorldQueryService* worldQueryService=nullptr;
const Kite::SDK::PluginBusService* busService=nullptr;
std::uint64_t owner=0;
constexpr std::uint64_t kTerrainWalkableProviderId = 1u;
constexpr std::uint64_t kTerrainWorldQueryProviderId = 1u;
struct TrackedTerrain {
    Kite::SDK::EntityRef Entity{};
    Data* Instance=nullptr;
};
std::mutex instancesMutex;
std::vector<TrackedTerrain> trackedInstances;
std::vector<Kite::SDK::Transform> scratchTransforms;
std::vector<Kite::SDK::DebugLineDesc> scratchLines;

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
void* Create(void*,Kite::SDK::EntityRef entity,const char* bytes,std::uint32_t count) {
    try {
        auto value=std::make_unique<Data>();
        if(count && (!bytes||!value->Read(std::string(bytes,count)))) return nullptr;
        if(!value->DataPath.empty() && assetIOService) {
            (void)KiteTerrain::TerrainContainer::LoadFromVfs(value->DataPath.c_str(), assetIOService, owner, *value);
        }
        value->EnsureRuntimeStorage(false);
        value->SceneId = entity.Scene;
        value->EntityId = entity.Entity;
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
        for(auto& c : copy->Chunks) { c.RenderProxyId = 0u; c.PhysicsBodyId = 0u; c.DirtyFlags = 0x7u; }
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
    KiteTerrain::TerrainMeshBuilder::SyncChunkMeshesAndMaterials(services, procGeoService, owner, *data, false);
}
void Stop(void*,void* value,Kite::SDK::EntityRef) { static_cast<Data*>(value)->Running=false; }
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
    KiteTerrain::TerrainMeshBuilder::SyncChunkMeshesAndMaterials(services, procGeoService, owner, data, false);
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
    std::uint64_t currentScene=0u;
    auto flushScene=[&]() {
        if(currentScene!=0u&&!scratchLines.empty()) {
            services->SubmitDebugLines(services->User,owner,currentScene,"Terrain",scratchLines.data(),static_cast<std::uint32_t>(scratchLines.size()));
            scratchLines.clear();
        }
    };
    auto pushDesc=[&](const Kite::SDK::Transform& t,const float* a,const float* b) {
        Kite::SDK::DebugLineDesc desc{};
        TransformPoint(t,a,desc.From);
        TransformPoint(t,b,desc.To);
        desc.Color[0]=0.3f; desc.Color[1]=1.f; desc.Color[2]=0.2f; desc.Color[3]=1.f;
        desc.DepthTest=1u;
        scratchLines.push_back(desc);
    };
    for(std::uint32_t idx=0;idx<count;++idx) {
        auto* data=static_cast<Data*>(instances[idx]);
        if(!data||!data->Running||!data->Valid()) continue;
        KiteTerrain::TerrainMeshBuilder::SyncChunkMeshesAndMaterials(services, procGeoService, owner, *data, false);
        const std::uint64_t sceneId=entities[idx].Scene;
        if(sceneId==0u) continue;
        if(sceneId!=currentScene) {
            flushScene();
            currentScene=sceneId;
        }
        const Kite::SDK::Transform& t=scratchTransforms[idx];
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
    };
    std::vector<Snapshot> sceneTerrains;
    {
        std::lock_guard<std::mutex> lock(instancesMutex);
        for(const auto& entry : trackedInstances) {
            if(entry.Entity.Scene==sceneId && entry.Instance && entry.Instance->Valid()) {
                sceneTerrains.push_back(Snapshot{entry.Entity, *entry.Instance});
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
        const std::uint32_t tagId = ComputeSurfaceTagId(data.SurfaceTag);
        const std::uint32_t w = data.Width;
        const std::uint32_t d = data.Depth;
        verticesXYZ.resize(std::size_t(w) * d * 3u);
        for(std::uint32_t z=0; z<d; ++z) {
            for(std::uint32_t x=0; x<w; ++x) {
                const float localPt[3] = {
                    x * data.Spacing,
                    data.Elevation + data.Heights[std::size_t(z) * w + x],
                    z * data.Spacing
                };
                float worldPt[3]{};
                TransformPoint(t, localPt, worldPt);
                const std::size_t vIdx = (std::size_t(z) * w + x) * 3u;
                verticesXYZ[vIdx + 0u] = worldPt[0];
                verticesXYZ[vIdx + 1u] = worldPt[1];
                verticesXYZ[vIdx + 2u] = worldPt[2];
            }
        }
        indices.clear();
        triSurfaceTags.clear();
        for(std::uint32_t z=0; z+1u<d; ++z) {
            for(std::uint32_t x=0; x+1u<w; ++x) {
                const std::uint32_t i00 = z * w + x;
                const std::uint32_t i10 = z * w + (x + 1u);
                const std::uint32_t i01 = (z + 1u) * w + x;
                const std::uint32_t i11 = (z + 1u) * w + (x + 1u);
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
        chunk.VertexCount = static_cast<std::uint32_t>(w * d);
        chunk.Indices = indices.data();
        chunk.IndexCount = static_cast<std::uint32_t>(indices.size());
        chunk.PerTriangleSurfaceTags = triSurfaceTags.data();
        chunk.TriangleCount = static_cast<std::uint32_t>(triSurfaceTags.size());
        emit(emitUser, &chunk);
    }
}
}
KITE_PLUGIN_EXPORT float* kite_terrain_elevation(void* value) noexcept { return value?&static_cast<Data*>(value)->Elevation:nullptr; }
KITE_PLUGIN_EXPORT float* kite_terrain_spacing(void* value) noexcept { return value?&static_cast<Data*>(value)->Spacing:nullptr; }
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
        assetIOService=static_cast<const Kite::SDK::AssetIOService*>(
            host->get_service(host->user_data,Kite::SDK::AssetIOServiceId,sizeof(Kite::SDK::AssetIOService)));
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
        }
        return true;
    } catch(...) { return false; }
}
KITE_PLUGIN_EXPORT void kite_plugin_stop() noexcept {
    if(busService && busService->UnregisterPluginInterface && owner!=0u) {
        busService->UnregisterPluginInterface(busService->User, owner, Kite::SDK::Contracts::kTerrainSurfaceInterfaceV1);
    }
    if(worldQueryService && worldQueryService->UnregisterTerrainSurfaceProvider && owner!=0u) {
        worldQueryService->UnregisterTerrainSurfaceProvider(worldQueryService->User, owner, kTerrainWorldQueryProviderId);
    }
    if(navService && navService->UnregisterWalkableGeometryProvider && owner!=0u) {
        navService->UnregisterWalkableGeometryProvider(navService->User, owner, kTerrainWalkableProviderId);
    }
    {
        std::lock_guard<std::mutex> lock(instancesMutex);
        for(auto& entry : trackedInstances) {
            if(entry.Instance) {
                KiteTerrain::TerrainMeshBuilder::DestroyRenderHandles(procGeoService, owner, *entry.Instance);
            }
        }
        trackedInstances.clear();
    }
    scratchTransforms.clear(); scratchLines.clear();
    busService=nullptr; worldQueryService=nullptr; assetIOService=nullptr; procGeoService=nullptr; navService=nullptr; services=nullptr; owner=0;
}
