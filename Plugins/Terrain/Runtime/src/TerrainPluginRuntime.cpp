#include <Kite/PluginSDK.hpp>
#include <KiteTerrain/NativeTerrain.hpp>
#include <algorithm>
#include <memory>
#include <vector>
namespace {
using Data=KiteTerrain::NativeTerrain;
const Kite::SDK::RuntimeServices* services=nullptr;
std::uint64_t owner=0;
std::vector<Kite::SDK::Transform> scratchTransforms;
std::vector<Kite::SDK::DebugLineDesc> scratchLines;
void* Create(void*,Kite::SDK::EntityRef,const char* bytes,std::uint32_t count) {
    try { auto value=std::make_unique<Data>(); if(count && (!bytes||!value->Read(std::string(bytes,count)))) return nullptr; return value.release(); }
    catch(...) { return nullptr; }
}
void Destroy(void*,void* value) { delete static_cast<Data*>(value); }
bool Serialize(void*,const void* value,Kite::SDK::TextSink sink,void* user) {
    try { if(!value||!sink) return false; auto text=static_cast<const Data*>(value)->Write(); return !text.empty()&&sink(user,text.data(),static_cast<std::uint32_t>(text.size())); }
    catch(...) { return false; }
}
void* Clone(void*,const void* value,Kite::SDK::EntityRef,const Kite::SDK::EntityRemap*,std::uint32_t) {
    try { if(!value) return nullptr; auto copy=std::make_unique<Data>(*static_cast<const Data*>(value)); copy->Running=false; return copy.release(); }
    catch(...) { return nullptr; }
}
void Start(void*,void* value,Kite::SDK::EntityRef) { static_cast<Data*>(value)->Running=true; }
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
    const auto& data=*static_cast<Data*>(value); if(!data.Running||!data.Valid()) return;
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
        const auto* data=static_cast<const Data*>(instances[idx]);
        if(!data||!data->Running||!data->Valid()) continue;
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
        owner=host->owner_id; Kite::SDK::ComponentType type{};
        type.StructSize=sizeof(type); type.TypeId="kite.terrain/Terrain"; type.Schema=1; type.Required=true;
        type.Create=Create; type.Destroy=Destroy; type.Serialize=Serialize; type.Clone=Clone; type.Start=Start; type.Stop=Stop; type.Update=Update; type.UpdateBatch=UpdateBatch;
        return services->RegisterComponent(services->User,owner,&type);
    } catch(...) { return false; }
}
KITE_PLUGIN_EXPORT void kite_plugin_stop() noexcept { scratchTransforms.clear(); scratchLines.clear(); services=nullptr; owner=0; }
