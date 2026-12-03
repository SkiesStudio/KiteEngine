#include <Kite/PluginSDK.hpp>
#include <KiteSpline/NativeSpline.hpp>
#include <algorithm>
#include <memory>
#include <vector>
namespace {
using Data=KiteSpline::NativeSpline;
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
    const float color[]{0.2f,0.7f,1.f,1.f}; services->DebugLine(services->User,owner,entity.Scene,from,to,color);
}
void Update(void*,void* value,Kite::SDK::EntityRef entity,Kite::SDK::Phase phase,float) {
    if(!services||!value||phase!=Kite::SDK::Phase::Late) return;
    const auto& data=*static_cast<Data*>(value); if(!data.Running||!data.Valid()) return;
    Kite::SDK::Transform transform{}; if(!services->GetTransform(services->User,owner,entity,&transform)) return;
    for(std::size_t i=1;i<data.Points.size();++i) Line(entity,transform,data.Points[i-1].data(),data.Points[i].data());
}
void UpdateBatch(void*,void* const* instances,const Kite::SDK::EntityRef* entities,std::uint32_t count,Kite::SDK::Phase phase,float) {
    if(!services||!instances||!entities||count==0u||phase!=Kite::SDK::Phase::Late) return;
    scratchTransforms.resize(count);
    services->BatchGetTransforms(services->User,owner,entities,scratchTransforms.data(),count);
    scratchLines.clear();
    std::uint64_t currentScene=0u;
    auto flushScene=[&]() {
        if(currentScene!=0u&&!scratchLines.empty()) {
            services->SubmitDebugLines(services->User,owner,currentScene,"Spline",scratchLines.data(),static_cast<std::uint32_t>(scratchLines.size()));
            scratchLines.clear();
        }
    };
    for(std::uint32_t idx=0;idx<count;++idx) {
        const auto* value=static_cast<const Data*>(instances[idx]);
        if(!value||!value->Running||!value->Valid()) continue;
        const std::uint64_t sceneId=entities[idx].Scene;
        if(sceneId==0u) continue;
        if(sceneId!=currentScene) {
            flushScene();
            currentScene=sceneId;
        }
        const Kite::SDK::Transform& t=scratchTransforms[idx];
        for(std::size_t p=1;p<value->Points.size();++p) {
            Kite::SDK::DebugLineDesc desc{};
            TransformPoint(t,value->Points[p-1].data(),desc.From);
            TransformPoint(t,value->Points[p].data(),desc.To);
            desc.Color[0]=0.2f; desc.Color[1]=0.7f; desc.Color[2]=1.f; desc.Color[3]=1.f;
            desc.DepthTest=1u;
            scratchLines.push_back(desc);
        }
    }
    flushScene();
}
}
KITE_PLUGIN_EXPORT float* kite_spline_width(void* value) noexcept { return value?&static_cast<Data*>(value)->Width:nullptr; }
KITE_PLUGIN_EXPORT float* kite_spline_step(void* value) noexcept { return value?&static_cast<Data*>(value)->Step:nullptr; }
#if defined(KITE_PLUGIN_DESCRIPTOR) && defined(KITE_PLUGIN_ID) && defined(KITE_PLUGIN_MODULE_NAME)
KITE_PLUGIN_DESCRIPTOR(KITE_PLUGIN_ID,KITE_PLUGIN_MODULE_NAME)
#endif
KITE_PLUGIN_EXPORT bool kite_plugin_start(const Kite::PluginRuntime::PluginHostApi* host) noexcept {
    try {
        if(!host||host->struct_size!=sizeof(*host)||host->abi_version!=Kite::PluginRuntime::kPluginAbiVersion||!host->get_service) return false;
        services=static_cast<const Kite::SDK::RuntimeServices*>(host->get_service(host->user_data,Kite::SDK::RuntimeService,sizeof(Kite::SDK::RuntimeServices)));
        if(!services||services!=KiteRuntimeHost_GetV1()) return false;
        owner=host->owner_id; Kite::SDK::ComponentType type{};
        type.StructSize=sizeof(type); type.TypeId="kite.spline/Spline"; type.Schema=1; type.Required=true;
        type.Create=Create; type.Destroy=Destroy; type.Serialize=Serialize; type.Clone=Clone; type.Start=Start; type.Stop=Stop; type.Update=Update; type.UpdateBatch=UpdateBatch;
        return services->RegisterComponent(services->User,owner,&type);
    } catch(...) { return false; }
}
KITE_PLUGIN_EXPORT void kite_plugin_stop() noexcept { scratchTransforms.clear(); scratchLines.clear(); services=nullptr; owner=0; }
